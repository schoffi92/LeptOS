/*
 * gltest - a boot self-test for LeptOS's OpenGL (libGL.so, lib/gl).
 *
 * Everything is drawn offscreen, into a context with no window, and read
 * back with lglCopyToXRGB; the expected pixels are worked out here from
 * the rules the library follows, not from pictures:
 *
 *   - errors: a bad enum, glEnd without glBegin, a matrix stack underflow
 *   - matrices: glTranslate, glRotate, glPushMatrix/glPopMatrix
 *   - coverage: a pixel is drawn when its centre is inside; two triangles
 *     sharing an edge, and a fan of eight around a point, cover every
 *     pixel once (no gaps, no pixel drawn twice)
 *   - depth: the nearer of two quads wins, in either drawing order
 *   - smooth and flat shading; colours at given pixels
 *   - perspective: a colour across a floor is right at a given row (what
 *     plain linear interpolation would get wrong)
 *   - clipping: a floor reaching behind the eye is cut at the near plane
 *     and drawn below the horizon only; a huge triangle cut by the sides
 *   - culling and polygon modes; lines and points
 *   - vertex arrays draw what glBegin/glEnd draw
 *   - textures: nearest texels, repeat, modulate, linear weights,
 *     mipmap level choice, completeness, luminance, sub-images, texgen
 *   - fragments: blending, logic op, colour mask, alpha, scissor,
 *     stencil, fog, polygon offset, line and polygon stipple
 *   - pixels: glDrawPixels, glReadPixels, zoom, glCopyPixels, transfer,
 *     glBitmap, the raster position
 *   - lighting: diffuse, specular, ambient, emission, attenuation, spot,
 *     colour material, two-sided, GL_NORMALIZE; clip planes; glRect
 *   - display lists: compile, execute, nesting, glCallLists, arrays and
 *     images copied when the list is made, errors when it runs
 *   - glPushAttrib/glPopAttrib by group, the stack limits, client state
 *   - selection hit records and depths; feedback tokens and vertices
 *   - evaluators: a Bezier curve, grids and meshes, a colour map, a
 *     patch and its automatic normal
 *   - post-processing (lglSetPost): the colour table (brightness,
 *     contrast, gamma), saturation, vignette, scanlines and dither against
 *     sums done here; the order fixed; bad chains refused, the old one
 *     kept; "" back to the plain copy; the pass effects: blur (one
 *     pixel's 5x5 spread, a flat picture kept, two passes reaching
 *     further), pixelate's block averages, sharpen's overshoot, fxaa
 *     softening a stair-stepped edge, bloom spilling round a bright square
 *     only, refused values, an odd-sized context resized; the depth
 *     effects: fog by distance (from the projection, from lglSetPostDepth,
 *     an orthographic one, a colour given), refused without a depth
 *     buffer; depth of field sharp at the focus, blurred behind it, half
 *     at focus + range; the program's own effect (lglSetPostCallback):
 *     its pixels and distances, before the per-pixel effects
 *   - GLU: gluPerspective, gluLookAt, gluProject/gluUnProject,
 *     gluPickMatrix, gluScaleImage, gluBuild2DMipmaps, quadrics (disk,
 *     sphere, cylinder; draw style, orientation, texture coordinates,
 *     the error callback), the strings
 *
 *   - the extensions games ask for: env_add, point parameters (a point's
 *     size by distance, the minimum, attrib, refusals), compiled vertex
 *     arrays (lock, draw, unlock), generated mipmaps (levels made, made
 *     again on a sub-image, complete with a mipmap filter)
 *   - threads (lglSetThreads): one scene of everything (lighting,
 *     textures, depth, stencil, blending, polygon offset, stipple,
 *     scissor) drawn on 1, 2, 3, 4 and 7 threads: the same colours,
 *     depths and stencil, bit for bit; lines and points after queued
 *     triangles on top; glReadPixels right after glEnd sees the triangles
 *
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */
#include <GL/gl.h>
#include <GL/glu.h>
#include <GL/lept.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 64
#define H 64

static int failures;
static uint32_t pix[W * H];         /* the picture, top row first */

static void check(int ok, const char *what)
{
    printf("gltest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static void grab(LGLcontext *ctx)
{
    lglCopyToXRGB(ctx, pix, W, W, H);
}

/* The pixel at GL's (x, y): row 0 is the bottom. */
static uint32_t at(int x, int y)
{
    return pix[(H - 1 - y) * W + x];
}

static int chan(uint32_t p, int i)  /* 0 red, 1 green, 2 blue */
{
    return (int)(p >> (16 - 8 * i)) & 0xFF;
}

static int near_color(uint32_t p, float r, float g, float b, int tol)
{
    return abs(chan(p, 0) - (int)lrintf(r * 255)) <= tol &&
           abs(chan(p, 1) - (int)lrintf(g * 255)) <= tol &&
           abs(chan(p, 2) - (int)lrintf(b * 255)) <= tol;
}

/* Pixels = window coordinates: an orthographic projection of the buffer. */
static void pixel_space(void)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

static void clear(void)
{
    glClearColor(0, 0, 0, 0);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static int count_lit(void)
{
    int n = 0;
    for (int i = 0; i < W * H; i++)
        if (pix[i] & 0xFFFFFF)
            n++;
    return n;
}

/* ---- the checks -------------------------------------------------------- */

static void test_errors(void)
{
    check(glGetError() == GL_NO_ERROR, "no error at the start");
    glBegin(0x1234);
    check(glGetError() == GL_INVALID_ENUM, "glBegin with a bad mode: GL_INVALID_ENUM");
    glEnd();
    check(glGetError() == GL_INVALID_OPERATION, "glEnd without glBegin: GL_INVALID_OPERATION");
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    check(glGetError() == GL_STACK_UNDERFLOW, "popping the last matrix: GL_STACK_UNDERFLOW");
    glBegin(GL_TRIANGLES);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnd();
    check(glGetError() == GL_INVALID_OPERATION, "glClear inside glBegin: GL_INVALID_OPERATION");
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    check(vp[0] == 0 && vp[1] == 0 && vp[2] == W && vp[3] == H,
          "the first glMakeCurrent sets the viewport to the buffer");
    const char *v = (const char *)glGetString(GL_VERSION);
    check(v && !strncmp(v, "1.1", 3), "GL_VERSION starts with 1.1");
}

static void test_matrices(void)
{
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(1, 2, 3);
    float m[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, m);
    check(m[12] == 1 && m[13] == 2 && m[14] == 3 && m[0] == 1 && m[15] == 1,
          "glTranslate puts the offset in m[12..14] (column-major)");
    glLoadIdentity();
    glRotatef(90, 0, 0, 1);
    glGetFloatv(GL_MODELVIEW_MATRIX, m);
    /* x axis -> y axis: column 0 is (0, 1, 0). */
    check(fabsf(m[0]) < 1e-6f && fabsf(m[1] - 1) < 1e-6f && fabsf(m[4] + 1) < 1e-6f,
          "glRotate 90 degrees about z turns x into y");
    glPushMatrix();
    glScalef(2, 2, 2);
    glPopMatrix();
    float m2[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, m2);
    check(!memcmp(m, m2, sizeof m), "glPopMatrix brings the pushed matrix back");
    GLint depth;
    glGetIntegerv(GL_MODELVIEW_STACK_DEPTH, &depth);
    check(depth == 1, "the stack depth is 1 again");
    glLoadIdentity();
}

/* Which pixels each of several triangles covers, drawn one at a time. */
static void cover(LGLcontext *ctx, const float (*tri)[6], int n, uint8_t *count)
{
    memset(count, 0, W * H);
    for (int t = 0; t < n; t++) {
        clear();
        glColor3f(1, 1, 1);
        glBegin(GL_TRIANGLES);
        glVertex2f(tri[t][0], tri[t][1]);
        glVertex2f(tri[t][2], tri[t][3]);
        glVertex2f(tri[t][4], tri[t][5]);
        glEnd();
        grab(ctx);
        for (int i = 0; i < W * H; i++)
            if (pix[i] & 0xFFFFFF)
                count[i]++;
    }
}

static void test_coverage(LGLcontext *ctx)
{
    pixel_space();
    uint8_t count[W * H];

    /* A rectangle split along its diagonal. Its sides avoid pixel centres,
       so the pixels it must cover are exactly those whose centres are
       inside; the diagonal crosses centres, and those must be drawn once. */
    const float x0 = 10.3f, y0 = 7.7f, x1 = 50.6f, y1 = 41.2f;
    const float sq[2][6] = { { x0, y0, x1, y0, x1, y1 }, { x0, y0, x1, y1, x0, y1 } };
    cover(ctx, sq, 2, count);
    int twice = 0, wrong = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int inside = x + 0.5f > x0 && x + 0.5f < x1 && y + 0.5f > y0 && y + 0.5f < y1;
            int n = count[(H - 1 - y) * W + x];
            if (n > 1) twice++;
            if ((n > 0) != inside) wrong++;
        }
    check(twice == 0, "two triangles sharing an edge draw no pixel twice");
    check(wrong == 0, "they cover exactly the pixels whose centres are inside");

    /* A fan of eight triangles around (32, 32): spokes through pixel
       centres and corners alike. */
    float fan[8][6];
    for (int i = 0; i < 8; i++) {
        float a0 = (float)i * 0.785398f, a1 = (float)(i + 1) * 0.785398f;
        fan[i][0] = 32; fan[i][1] = 32;
        fan[i][2] = 32 + 25 * cosf(a0); fan[i][3] = 32 + 25 * sinf(a0);
        fan[i][4] = 32 + 25 * cosf(a1); fan[i][5] = 32 + 25 * sinf(a1);
    }
    cover(ctx, (const float (*)[6])fan, 8, count);
    twice = 0;
    int hole = 0;
    for (int y = 20; y < 44; y++)
        for (int x = 20; x < 44; x++) {
            int n = count[(H - 1 - y) * W + x];
            if (n > 1) twice++;
            if (n == 0) hole++;     /* the inner 24 x 24 is well inside r = 25 * cos(22.5) */
        }
    check(twice == 0 && hole == 0, "a fan of eight triangles: every pixel near the centre once");
}

static void quad(float x0, float y0, float x1, float y1, float z)
{
    glBegin(GL_QUADS);
    glVertex3f(x0, y0, z);
    glVertex3f(x1, y0, z);
    glVertex3f(x1, y1, z);
    glVertex3f(x0, y1, z);
    glEnd();
}

static void test_depth(LGLcontext *ctx)
{
    pixel_space();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    /* glOrtho(.., -1, 1): eye z 0.5 is nearer than eye z -0.5. */
    clear();
    glColor3f(1, 0, 0); quad(8, 8, 40, 40, -0.5f);      /* far, red */
    glColor3f(0, 1, 0); quad(24, 24, 56, 56, 0.5f);     /* near, green */
    grab(ctx);
    int a = at(30, 30) == 0x00FF00;
    clear();
    glColor3f(0, 1, 0); quad(24, 24, 56, 56, 0.5f);
    glColor3f(1, 0, 0); quad(8, 8, 40, 40, -0.5f);
    grab(ctx);
    int b = at(30, 30) == 0x00FF00 && at(10, 10) == 0xFF0000;
    check(a && b, "depth test: the nearer quad wins in either order");
    glDepthMask(GL_FALSE);
    clear();                        /* depth not cleared: still from before */
    glColor3f(0, 0, 1); quad(0, 0, 64, 64, 0.0f);
    grab(ctx);
    check(at(30, 30) == 0x000000 && at(5, 5) == 0x0000FF,
          "glDepthMask(GL_FALSE): glClear keeps the depth buffer");
    glDepthMask(GL_TRUE);
    glDisable(GL_DEPTH_TEST);
}

static void test_shading(LGLcontext *ctx)
{
    pixel_space();
    clear();
    glShadeModel(GL_SMOOTH);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(2, 2);
    glColor3f(0, 1, 0); glVertex2f(62, 2);
    glColor3f(0, 0, 1); glVertex2f(2, 62);
    glEnd();
    grab(ctx);
    /* Pixel (20, 10): centre (20.5, 10.5); barycentric weights of the
       green and blue corners are (x - 2) / 60 and (y - 2) / 60. */
    float g = 18.5f / 60, bl = 8.5f / 60, r = 1 - g - bl;
    check(near_color(at(20, 10), r, g, bl, 1), "smooth shading: the colour at a pixel centre");

    clear();
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(2, 2);
    glColor3f(0, 1, 0); glVertex2f(62, 2);
    glColor3f(0, 0, 1); glVertex2f(2, 62);
    glEnd();
    grab(ctx);
    check(at(20, 10) == 0x0000FF && at(5, 5) == 0x0000FF, "flat shading: the last vertex's colour");
    glShadeModel(GL_SMOOTH);
}

static void perspective(void)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1, 1, -1, 1, 1, 10);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

static void test_perspective(LGLcontext *ctx)
{
    perspective();
    clear();
    /* A floor at y = -1 from z = -1 to z = -9, red 0 near, 1 far. */
    glBegin(GL_QUADS);
    glColor3f(0, 0, 0); glVertex3f(-1, -1, -1);
    glColor3f(0, 0, 0); glVertex3f( 1, -1, -1);
    glColor3f(1, 0, 0); glVertex3f( 1, -1, -9);
    glColor3f(1, 0, 0); glVertex3f(-1, -1, -9);
    glEnd();
    grab(ctx);
    /* Row 20: its centre is at ndc y = 20.5 / 32 - 1, which the floor
       reaches at depth z = 1 / -ndc_y; red there is (z - 1) / 8. */
    float ndc = 20.5f / 32 - 1, z = 1 / -ndc, red = (z - 1) / 8;
    check(near_color(at(32, 20), red, 0, 0, 2), "perspective-correct colour across a floor");

    clear();
    /* The same floor reaching to z = +5, behind the eye: it must be cut at
       the near plane, and nothing may appear above the horizon. */
    glColor3f(1, 1, 1);
    glBegin(GL_QUADS);
    glVertex3f(-1, -1, 5);
    glVertex3f( 1, -1, 5);
    glVertex3f( 1, -1, -9);
    glVertex3f(-1, -1, -9);
    glEnd();
    grab(ctx);
    int above = 0;
    for (int y = 32; y < H; y++)
        for (int x = 0; x < W; x++)
            if (at(x, y)) above++;
    check(above == 0 && at(32, 2) != 0 && at(32, 26) != 0,
          "a floor reaching behind the eye: clipped at the near plane");

    pixel_space();
    clear();
    /* A triangle far bigger than the window: clipped by the sides. */
    glColor3f(1, 1, 1);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1000, -1000);
    glVertex2f(3000, -1000);
    glVertex2f(-1000, 3000);
    glEnd();
    grab(ctx);
    check(count_lit() == W * H, "a huge triangle fills the window");
}

static void test_cull_modes(LGLcontext *ctx)
{
    pixel_space();
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    clear();
    glColor3f(1, 1, 1);
    glBegin(GL_TRIANGLES);          /* clockwise: a back face */
    glVertex2f(10, 10); glVertex2f(10, 50); glVertex2f(50, 10);
    glEnd();
    grab(ctx);
    int culled = count_lit() == 0;
    glFrontFace(GL_CW);
    clear();
    glBegin(GL_TRIANGLES);
    glVertex2f(10, 10); glVertex2f(10, 50); glVertex2f(50, 10);
    glEnd();
    grab(ctx);
    check(culled && count_lit() > 0, "culling: a clockwise triangle is a back face, unless glFrontFace(GL_CW)");
    glFrontFace(GL_CCW);
    glDisable(GL_CULL_FACE);

    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    clear();
    quad(10.5f, 10.5f, 50.5f, 50.5f, 0);
    grab(ctx);
    check(at(10, 30) && at(30, 10) && !at(30, 30) && !at(25, 25),
          "GL_LINE mode: the quad's outline, not its inside or diagonal");
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

static void test_lines_points(LGLcontext *ctx)
{
    pixel_space();
    clear();
    glBegin(GL_LINES);
    glVertex2f(2, 5.5f);
    glVertex2f(12, 5.5f);
    glEnd();
    grab(ctx);
    int n = count_lit();
    check(n == 10 && at(2, 5) && at(11, 5) && !at(12, 5), "a line: one pixel a column, the last left out");

    clear();
    glLineWidth(3);
    glBegin(GL_LINES);
    glVertex2f(2, 5.5f);
    glVertex2f(12, 5.5f);
    glEnd();
    glLineWidth(1);
    grab(ctx);
    check(count_lit() == 30 && at(5, 4) && at(5, 6), "a line 3 pixels wide");

    clear();
    glPointSize(3);
    glBegin(GL_POINTS);
    glVertex2f(20.5f, 20.5f);
    glEnd();
    glPointSize(1);
    grab(ctx);
    check(count_lit() == 9 && at(19, 19) && at(21, 21), "a point of size 3: 3 x 3 pixels");
}

static void test_arrays(LGLcontext *ctx)
{
    static const float pos[] = { 5, 5, 60, 8, 30, 58, 50, 50 };
    static const unsigned char col[] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255 };
    static const unsigned short idx[] = { 0, 1, 2, 1, 3, 2 };
    pixel_space();
    clear();
    glBegin(GL_TRIANGLES);
    for (int i = 0; i < 6; i++) {
        int k = idx[i];
        glColor4ub(col[k * 4], col[k * 4 + 1], col[k * 4 + 2], col[k * 4 + 3]);
        glVertex2f(pos[k * 2], pos[k * 2 + 1]);
    }
    glEnd();
    grab(ctx);
    uint32_t *immediate = malloc(sizeof pix);
    memcpy(immediate, pix, sizeof pix);

    clear();
    glVertexPointer(2, GL_FLOAT, 0, pos);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    grab(ctx);
    check(!memcmp(immediate, pix, sizeof pix) && count_lit() > 500,
          "glDrawElements draws what glBegin/glEnd draws");
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    free(immediate);
}

/* ---- textures ---------------------------------------------------------- */

static void tquad(float x0, float y0, float x1, float y1, float s1, float t1)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0);   glVertex2f(x0, y0);
    glTexCoord2f(s1, 0);  glVertex2f(x1, y0);
    glTexCoord2f(s1, t1); glVertex2f(x1, y1);
    glTexCoord2f(0, t1);  glVertex2f(x0, y1);
    glEnd();
}

/* A 4 x 4 texture: texel (i, j) has red 64 i, green 64 j, blue 255. */
static GLubyte tex4[4 * 4 * 4];
static uint32_t tex4_texel(int i, int j)
{
    return (uint32_t)(64 * i) << 16 | (uint32_t)(64 * j) << 8 | 0xFF;
}

static void test_textures(LGLcontext *ctx)
{
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            GLubyte *p = &tex4[(j * 4 + i) * 4];
            p[0] = (GLubyte)(64 * i); p[1] = (GLubyte)(64 * j); p[2] = 255; p[3] = 255;
        }
    GLuint names[2];
    glGenTextures(2, names);
    check(names[0] && names[1] && names[0] != names[1], "glGenTextures: two different names");
    glBindTexture(GL_TEXTURE_2D, names[0]);
    check(glIsTexture(names[0]), "glIsTexture after the first glBindTexture");
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    GLint w = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    check(w == 4, "glGetTexLevelParameter: the width");
    glEnable(GL_TEXTURE_2D);

    /* 4 texels over 32 pixels: texel i covers pixels 8 i .. 8 i + 7. */
    pixel_space();
    clear();
    tquad(0, 0, 32, 32, 1, 1);
    grab(ctx);
    int ok = 1;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
            ok &= at(8 * i + 4, 8 * j + 4) == tex4_texel(i, j) &&
                  at(8 * i, 8 * j) == tex4_texel(i, j) && at(8 * i + 7, 8 * j + 7) == tex4_texel(i, j);
    check(ok, "nearest: each texel covers its 8 x 8 pixels");

    /* s to 2 over the same 32 pixels: the texture twice (GL_REPEAT). */
    clear();
    tquad(0, 0, 32, 32, 2, 2);
    grab(ctx);
    check(at(2, 2) == tex4_texel(0, 0) && at(18, 2) == tex4_texel(0, 0) &&
          at(30, 30) == tex4_texel(3, 3) && at(14, 14) == tex4_texel(3, 3),
          "GL_REPEAT: s and t past 1 wrap around");

    /* GL_MODULATE with a grey colour: the texel times 0.5. */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3f(0.5f, 0.5f, 0.5f);
    clear();
    tquad(0, 0, 32, 32, 1, 1);
    grab(ctx);
    check(near_color(at(28, 4), 192 / 255.0f * 0.5f, 0, 0.5f, 1), "GL_MODULATE: texel times colour");
    glColor3f(1, 1, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);

    /* Linear: a 2 x 1 black-white texture over 64 pixels. Pixel x is at
       s = (x + 0.5) / 64, u = 2 s - 0.5 texels from the first centre: the
       white weight is u, clamped to the edge texels. */
    static const GLubyte bw[2 * 4] = { 0, 0, 0, 255, 255, 255, 255, 255 };
    glBindTexture(GL_TEXTURE_2D, names[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, bw);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    clear();
    tquad(0, 0, 64, 8, 1, 1);
    grab(ctx);
    float u31 = 2 * 31.5f / 64 - 0.5f;
    check(near_color(at(31, 4), u31, u31, u31, 1) && at(2, 4) == 0 && at(62, 4) == 0xFFFFFF,
          "GL_LINEAR: the weight between two texels; edge texels held");

    /* Mipmaps: level 0 red (4 x 4), 1 green, 2 blue. One texel a pixel
       is lambda 0 (level 0); two texels a pixel lambda 1; four lambda 2. */
    static GLubyte lv[16 * 4];
    const GLubyte rgb[3][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 } };
    glBindTexture(GL_TEXTURE_2D, names[0]);
    for (int l = 0, n = 4; l < 3; l++, n /= 2) {
        for (int i = 0; i < n * n; i++) {
            memcpy(&lv[i * 4], rgb[l], 3);
            lv[i * 4 + 3] = 255;
        }
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, lv);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    clear();
    tquad(0, 0, 4, 4, 1, 1);
    tquad(10, 0, 12, 2, 1, 1);
    tquad(20, 0, 21, 1, 1, 1);
    grab(ctx);
    check(at(1, 1) == 0xFF0000 && at(10, 0) == 0x00FF00 && at(20, 0) == 0x0000FF,
          "mipmaps: the level from the texels per pixel");

    /* Unfinished mipmaps: the texture is not complete, as if disabled. */
    glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glColor3f(1, 0, 1);
    clear();
    tquad(0, 0, 4, 4, 1, 1);
    grab(ctx);
    check(at(1, 1) == 0xFF00FF, "a mipmap level missing: texturing is off");
    glColor3f(1, 1, 1);

    /* A luminance texture: L into red, green and blue. */
    /* Rows padded to GL_UNPACK_ALIGNMENT (4): 2 values, 2 bytes of padding. */
    static const GLubyte lum[8] = { 100, 100, 0, 0, 100, 100, 0, 0 };
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, 2, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, lum);
    clear();
    tquad(0, 0, 4, 4, 1, 1);
    grab(ctx);
    check(at(1, 1) == 0x646464, "GL_LUMINANCE: one value for red, green and blue");

    /* glTexSubImage2D and glGetTexImage. */
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex4);
    static const GLubyte one[4] = { 1, 2, 3, 4 };
    glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one);
    static GLubyte back[4 * 4 * 4];
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    check(memcmp(&back[(1 * 4 + 2) * 4], one, 4) == 0 && memcmp(back, tex4, 4) == 0,
          "glTexSubImage2D changes one texel; glGetTexImage reads it back");

    /* Texture coordinates from glTexGen: s = x / 32, t = y / 32. */
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex4);
    const GLfloat sp[4] = { 1 / 32.0f, 0, 0, 0 }, tp[4] = { 0, 1 / 32.0f, 0, 0 };
    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glTexGenfv(GL_S, GL_OBJECT_PLANE, sp);
    glTexGenfv(GL_T, GL_OBJECT_PLANE, tp);
    glEnable(GL_TEXTURE_GEN_S);
    glEnable(GL_TEXTURE_GEN_T);
    clear();
    tquad(0, 0, 32, 32, 0, 0);
    grab(ctx);
    check(at(4, 4) == tex4_texel(0, 0) && at(28, 12) == tex4_texel(3, 1),
          "glTexGen GL_OBJECT_LINEAR: coordinates from the position");
    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_GEN_T);

    glDeleteTextures(2, names);
    GLint bound = -1;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    check(bound == 0 && !glIsTexture(names[0]), "glDeleteTextures: the binding falls back to 0");
    glDisable(GL_TEXTURE_2D);
}

/* ---- per-fragment operations ------------------------------------------- */

static void solid(float x0, float y0, float x1, float y1)
{
    glBegin(GL_QUADS);
    glVertex2f(x0, y0); glVertex2f(x1, y0); glVertex2f(x1, y1); glVertex2f(x0, y1);
    glEnd();
}

static int near_int(uint32_t p, int r, int g, int b)
{
    return abs(chan(p, 0) - r) <= 1 && abs(chan(p, 1) - g) <= 1 && abs(chan(p, 2) - b) <= 1;
}

/* ---- GL_ARB_multitexture ---------------------------------------------- */

/* A 1 x 1 texture of one colour, nearest, on the active unit. */
static void solid_texture(GLuint name, GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
    const GLubyte p[4] = { r, g, b, a };
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

/* A quad with unit 0's coordinate 0..s0 and unit 1's 0..s1 across x
   (t: 0..1 for both). */
static void mquad(float x0, float y0, float x1, float y1, float s0, float s1)
{
    glBegin(GL_QUADS);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0, 0);  glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0, 0);  glVertex2f(x0, y0);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, s0, 0); glMultiTexCoord2fARB(GL_TEXTURE1_ARB, s1, 0); glVertex2f(x1, y0);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, s0, 1); glMultiTexCoord2fARB(GL_TEXTURE1_ARB, s1, 1); glVertex2f(x1, y1);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0, 1);  glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0, 1);  glVertex2f(x0, y1);
    glEnd();
}

static void test_multitexture(LGLcontext *ctx)
{
    /* What there is. */
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_UNITS_ARB, &units);
    check(units == 4, "GL_MAX_TEXTURE_UNITS_ARB: 4");
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    check(ext && strstr(ext, "GL_ARB_multitexture"), "GL_EXTENSIONS names GL_ARB_multitexture");
    check(lglGetProcAddress("glActiveTextureARB") && lglGetProcAddress("glMultiTexCoord2fARB") &&
          lglGetProcAddress("glActiveTexture"), "lglGetProcAddress finds the ARB and GL 1.3 names");

    /* Each unit has its own state. */
    glDisable(GL_TEXTURE_2D);           /* unit 0's: test_textures left it on, */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);   /* and GL_REPLACE */
    glActiveTextureARB(GL_TEXTURE1_ARB);
    GLint active = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE_ARB, &active);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
    glMatrixMode(GL_TEXTURE);
    glTranslatef(0.5f, 0, 0);
    GLfloat m1[16], m0[16];
    glGetFloatv(GL_TEXTURE_MATRIX, m1);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glGetFloatv(GL_TEXTURE_MATRIX, m0);
    GLint env0 = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &env0);
    check(active == (GLint)GL_TEXTURE1_ARB && !glIsEnabled(GL_TEXTURE_2D) && env0 == GL_MODULATE &&
          m1[12] == 0.5f && m0[12] == 0.0f,
          "units keep their own enables, environment and texture matrix");
    glActiveTextureARB(GL_TEXTURE1_ARB);
    check(glIsEnabled(GL_TEXTURE_2D), "unit 1's GL_TEXTURE_2D is still on");
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glActiveTextureARB(GL_TEXTURE0_ARB + 4);
    check(glGetError() == GL_INVALID_ENUM, "glActiveTextureARB past the last unit: GL_INVALID_ENUM");

    /* glTexCoord is unit 0's, whichever unit is active; glMultiTexCoord
       the unit it names. */
    glTexCoord2f(0.25f, 0);
    glMultiTexCoord2fARB(GL_TEXTURE2_ARB, 0.75f, 0);
    GLfloat tc1[4], tc0[4], tc2[4];
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, tc1);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, tc0);
    glActiveTextureARB(GL_TEXTURE2_ARB);
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, tc2);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    check(tc0[0] == 0.25f && tc1[0] == 0.0f && tc2[0] == 0.75f && tc2[3] == 1.0f,
          "glTexCoord sets unit 0's coordinate; glMultiTexCoord the named unit's");

    /* Two textures on one quad, modulated: unit 0 (1, 0.5, 0) times the
       white colour, then unit 1 (0.5, 1, 1) times that. */
    GLuint t[3];
    glGenTextures(3, t);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    solid_texture(t[0], 255, 128, 0, 255);
    glEnable(GL_TEXTURE_2D);
    glActiveTextureARB(GL_TEXTURE1_ARB);
    solid_texture(t[1], 128, 255, 255, 255);     /* unit 1: still enabled */
    glColor3f(1, 1, 1);
    pixel_space();
    clear();
    mquad(0, 0, 16, 16, 1, 1);
    grab(ctx);
    check(near_color(at(8, 8), 0.502f, 0.502f, 0, 2),
          "two units: unit 1 modulates what unit 0 made");

    /* Unit 1 GL_REPLACE: it comes last, so its texel is the colour. */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    clear();
    mquad(0, 0, 16, 16, 1, 1);
    grab(ctx);
    check(at(8, 8) == 0x80FFFF, "the units go in order: unit 1's GL_REPLACE wins over unit 0");
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    /* Unit 0 off: the colour goes past it as it is, unit 1 still works. */
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glDisable(GL_TEXTURE_2D);
    glColor3f(1, 0.5f, 1);
    clear();
    mquad(0, 0, 16, 16, 1, 1);
    grab(ctx);
    check(near_color(at(8, 8), 0.502f, 0.5f, 1, 2), "unit 0 off, unit 1 on: only unit 1 textures");
    glColor3f(1, 1, 1);

    /* Coordinates of their own: unit 0 the 4 x 4 texture once across 32
       pixels (REPLACE), unit 1 a black-white 2 x 1 texture once (MODULATE):
       the left half keeps unit 0's texels, the right half is black. */
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, t[2]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    static const GLubyte wb[2 * 4] = { 255, 255, 255, 255, 0, 0, 0, 255 };
    glActiveTextureARB(GL_TEXTURE1_ARB);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, wb);
    clear();
    mquad(0, 0, 32, 32, 1, 1);
    grab(ctx);
    check(at(4, 4) == tex4_texel(0, 0) && at(12, 28) == tex4_texel(1, 3) &&
          at(20, 4) == 0 && at(28, 28) == 0,
          "each unit has its own coordinates");
    uint32_t immediate[W * H];
    memcpy(immediate, pix, sizeof pix);

    /* The same quad from arrays: a coordinate array per unit, chosen with
       glClientActiveTextureARB. */
    static const GLfloat xy[8] = { 0, 0, 32, 0, 32, 32, 0, 32 };
    static const GLfloat st[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, xy);
    for (int u = 0; u < 2; u++) {
        glClientActiveTextureARB(GL_TEXTURE0_ARB + u);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, 0, st);
    }
    glClientActiveTextureARB(GL_TEXTURE0_ARB);
    GLboolean on2 = glIsEnabled(GL_TEXTURE_COORD_ARRAY);
    glClientActiveTextureARB(GL_TEXTURE2_ARB);
    GLboolean off2 = glIsEnabled(GL_TEXTURE_COORD_ARRAY);
    clear();
    glDrawArrays(GL_QUADS, 0, 4);
    grab(ctx);
    check(on2 && !off2 && !memcmp(immediate, pix, sizeof pix),
          "glDrawArrays with two coordinate arrays draws the same");
    for (int u = 0; u < 2; u++) {
        glClientActiveTextureARB(GL_TEXTURE0_ARB + u);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    }
    glClientActiveTextureARB(GL_TEXTURE0_ARB);
    glDisableClientState(GL_VERTEX_ARRAY);

    /* In a display list. */
    GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    glActiveTextureARB(GL_TEXTURE3_ARB);
    glMultiTexCoord3fARB(GL_TEXTURE3_ARB, 0.5f, 0.25f, 2);
    glEndList();
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glCallList(list);
    GLint after = 0;
    GLfloat tc3[4];
    glGetIntegerv(GL_ACTIVE_TEXTURE_ARB, &after);
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, tc3);
    check(after == (GLint)GL_TEXTURE3_ARB && tc3[0] == 0.5f && tc3[1] == 0.25f && tc3[2] == 2,
          "glActiveTextureARB and glMultiTexCoord go into display lists");
    glDeleteLists(list, 1);

    /* glPushAttrib(GL_TEXTURE_BIT): every unit, and which one is active. */
    glActiveTextureARB(GL_TEXTURE1_ARB);
    glPushAttrib(GL_TEXTURE_BIT);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glPopAttrib();
    GLint env1 = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE_ARB, &active);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &env1);
    check(active == (GLint)GL_TEXTURE1_ARB && env1 == GL_MODULATE && glIsEnabled(GL_TEXTURE_2D),
          "glPopAttrib(GL_TEXTURE_BIT) brings back unit 1 and the active unit");

    /* Leave GL as the other tests expect it. */
    for (int u = 0; u < 4; u++) {
        glActiveTextureARB(GL_TEXTURE0_ARB + u);
        glDisable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glMultiTexCoord4fARB(GL_TEXTURE0_ARB + u, 0, 0, 0, 1);
    }
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glDeleteTextures(3, t);
}

/* ---- GL_EXT_texture_env_combine ---------------------------------------- */

/* Draw a 16 x 16 quad with the texture and environment of the moment, and
   say whether the pixel in it is about (r, g, b). */
static int combine_gives(LGLcontext *ctx, float r, float g, float b)
{
    clear();
    tquad(0, 0, 16, 16, 1, 1);
    grab(ctx);
    return near_color(at(8, 8), r, g, b, 2);
}

static void test_combine(LGLcontext *ctx)
{
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    check(ext && strstr(ext, "GL_EXT_texture_env_combine"), "GL_EXTENSIONS names GL_EXT_texture_env_combine");

    glPushAttrib(GL_TEXTURE_BIT | GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT);
    GLint func = 0, src2 = 0, op2 = 0;
    GLfloat scale = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, &func);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_SOURCE2_RGB_EXT, &src2);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_OPERAND2_RGB_EXT, &op2);
    glGetTexEnvfv(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, &scale);
    check(func == GL_MODULATE && src2 == GL_CONSTANT_EXT && op2 == GL_SRC_ALPHA && scale == 1.0f,
          "combine defaults: GL_MODULATE, source 2 the constant, operand 2 its alpha, scale 1");

    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 3.0f);
    int e1 = glGetError() == GL_INVALID_VALUE;
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_DECAL);
    int e2 = glGetError() == GL_INVALID_ENUM;
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_EXT, GL_SRC_COLOR);
    int e3 = glGetError() == GL_INVALID_ENUM;
    check(e1 && e2 && e3, "combine: a scale of 3, GL_DECAL, an alpha operand of colour are refused");

    /* One texel (0.4, 0.6, 0.8, 0.5) on unit 0. */
    GLuint t[2];
    glGenTextures(2, t);
    solid_texture(t[0], 102, 153, 204, 128);
    glEnable(GL_TEXTURE_2D);
    pixel_space();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);

    glColor3f(0.5f, 0.5f, 0.5f);
    check(combine_gives(ctx, 0.2f, 0.3f, 0.4f), "combine's defaults are GL_MODULATE's: texel times colour");

    const GLfloat konst[4] = { 0.1f, 0.9f, 0.3f, 0.25f };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, konst);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_CONSTANT_EXT);
    check(combine_gives(ctx, 0.1f, 0.9f, 0.3f), "GL_REPLACE of GL_CONSTANT_EXT: the constant colour");

    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_EXT, GL_ONE_MINUS_SRC_COLOR);
    check(combine_gives(ctx, 0.6f, 0.4f, 0.2f), "operand GL_ONE_MINUS_SRC_COLOR: 1 - the texel");
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_EXT, GL_SRC_COLOR);

    glColor3f(0.5f, 0.25f, 0.1f);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PRIMARY_COLOR_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_ADD);
    check(combine_gives(ctx, 0.9f, 0.85f, 0.9f), "GL_ADD: texel plus colour");
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_ADD_SIGNED_EXT);
    check(combine_gives(ctx, 0.4f, 0.35f, 0.4f), "GL_ADD_SIGNED_EXT: texel plus colour minus 0.5");

    /* Interpolate by the constant's alpha (0.25): texel 1/4, white 3/4. */
    glColor3f(1, 1, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_INTERPOLATE_EXT);
    check(combine_gives(ctx, 0.85f, 0.9f, 0.95f), "GL_INTERPOLATE_EXT: by source 2's alpha");

    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_MODULATE);
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 2.0f);
    check(combine_gives(ctx, 0.8f, 1.0f, 1.0f), "GL_RGB_SCALE_EXT 2: doubled, then clamped to 1");
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 1.0f);

    /* Alpha has its own function: seen through blending (colour times
       alpha). RGB white; alpha = texel alpha (0.5) + constant alpha (0.25). */
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_PRIMARY_COLOR_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_EXT, GL_ADD);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_EXT, GL_CONSTANT_EXT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ZERO);
    check(combine_gives(ctx, 0.752f, 0.752f, 0.752f), "GL_COMBINE_ALPHA_EXT: alpha by its own function");
    glDisable(GL_BLEND);

    /* GL_PREVIOUS_EXT is what unit 0 made, GL_PRIMARY_COLOR_EXT the colour
       before both: unit 0 replaces with the texel, unit 1 goes halfway
       from it back to the (black) colour. */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glActiveTextureARB(GL_TEXTURE1_ARB);
    solid_texture(t[1], 255, 255, 255, 255);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_INTERPOLATE_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_PREVIOUS_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PRIMARY_COLOR_EXT);
    const GLfloat half[4] = { 0, 0, 0, 0.5f };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, half);
    glColor3f(0, 0, 0);
    clear();
    mquad(0, 0, 16, 16, 1, 1);
    grab(ctx);
    check(near_color(at(8, 8), 0.2f, 0.3f, 0.4f, 2), "GL_PREVIOUS_EXT and GL_PRIMARY_COLOR_EXT on unit 1");

    /* A unit's result is clamped to 0..1 before the next unit sees it:
       unit 0 GL_ADD_SIGNED_EXT of the red texel 0.4 and black, -0.1, is 0;
       unit 1 adds the constant 0.5 to it. */
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_ADD_SIGNED_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PRIMARY_COLOR_EXT);
    glActiveTextureARB(GL_TEXTURE1_ARB);
    const GLfloat mid[4] = { 0.5f, 0.5f, 0.5f, 1 };
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, mid);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_ADD);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_PREVIOUS_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_CONSTANT_EXT);
    clear();
    mquad(0, 0, 16, 16, 1, 1);
    grab(ctx);
    check(chan(at(8, 8), 0) >= 126 && chan(at(8, 8), 0) <= 129,
          "a negative result is clamped to 0 before the next unit");
    glDisable(GL_TEXTURE_2D);
    glActiveTextureARB(GL_TEXTURE0_ARB);

    /* glPopAttrib(GL_TEXTURE_BIT) brings the combine state back. */
    glPopAttrib();
    glActiveTextureARB(GL_TEXTURE1_ARB);
    GLint mode1 = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &mode1);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, &func);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    check(mode1 == GL_MODULATE && func == GL_MODULATE && !glIsEnabled(GL_TEXTURE_2D),
          "glPopAttrib(GL_TEXTURE_BIT) brings back the combine state");
    glDeleteTextures(2, t);
    glColor3f(1, 1, 1);
}

static void test_fragments(LGLcontext *ctx)
{
    pixel_space();

    /* Blending: (1, 0, 0, 0.25) over (51, 102, 153) with SRC_ALPHA,
       ONE_MINUS_SRC_ALPHA: 0.25 * src + 0.75 * dst. */
    glClearColor(0.2f, 0.4f, 0.6f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 0, 0, 0.25f);
    solid(0, 0, 8, 8);
    glBlendFunc(GL_ONE, GL_ONE);        /* additive, saturating */
    glColor4f(0.5f, 0.8f, 0.6f, 1);
    solid(10, 0, 18, 8);
    glDisable(GL_BLEND);
    grab(ctx);
    check(near_int(at(4, 4), 64 + 38, 77, 115), "blend: alpha over the background");
    check(near_int(at(14, 4), 51 + 128, 255, 255), "blend: GL_ONE, GL_ONE adds and saturates");

    /* Logic op XOR: green background, yellow drawn: red is left. */
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_COLOR_LOGIC_OP);
    glLogicOp(GL_XOR);
    glColor3f(1, 1, 0);
    solid(0, 0, 8, 8);
    glDisable(GL_COLOR_LOGIC_OP);
    /* glColorMask: white drawn with red masked off. */
    glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_TRUE);
    glColor3f(1, 1, 1);
    solid(10, 0, 18, 8);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    grab(ctx);
    check(at(4, 4) == 0xFF0000, "logic op GL_XOR");
    check(at(14, 4) == 0x00FFFF, "glColorMask keeps the masked channel");

    /* Alpha test GL_GREATER 0.5: alpha 0.4 is thrown away, 0.6 kept. */
    clear();
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glColor4f(1, 1, 1, 0.4f);
    solid(0, 0, 8, 8);
    glColor4f(1, 1, 1, 0.6f);
    solid(10, 0, 18, 8);
    glDisable(GL_ALPHA_TEST);
    grab(ctx);
    check(at(4, 4) == 0 && at(14, 4) == 0xFFFFFF, "alpha test: only alpha > 0.5 drawn");

    /* Scissor: glClear and drawing stay inside the box (10, 10, 5 x 5). */
    clear();
    glEnable(GL_SCISSOR_TEST);
    glScissor(10, 10, 5, 5);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0, 0, 1);
    solid(12, 0, 64, 64);
    glDisable(GL_SCISSOR_TEST);
    grab(ctx);
    check(count_lit() == 25 && at(10, 10) == 0xFF0000 && at(14, 14) == 0x0000FF && at(20, 20) == 0,
          "scissor: clear and draw inside the box only");
    glColor3f(1, 1, 1);

    /* Stencil: mark a square (glStencilOp REPLACE, colour masked), then
       draw everywhere where the stencil equals 1. */
    clear();
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    solid(10, 10, 20, 20);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    solid(0, 0, 64, 64);
    /* GL_INCR twice over a part of it. */
    glStencilFunc(GL_ALWAYS, 0, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    solid(10, 10, 12, 12);
    solid(10, 10, 12, 12);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_STENCIL_TEST);
    grab(ctx);
    GLubyte st[2] = { 0, 0 };
    glReadPixels(10, 10, 2, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, st);
    check(count_lit() == 100 && at(10, 10) == 0xFFFFFF && at(9, 9) == 0,
          "stencil: drawing limited to the marked square");
    check(st[0] == 3 && st[1] == 3, "stencil: GL_INCR twice on 1 reads back 3");

    /* Fog. Eye distance 5 (z = -5): linear from 0 to 10 is f = 0.5, so
       half red, half the blue fog; GL_EXP with density 0.1 is e^-0.5. */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, 0, 20);
    glMatrixMode(GL_MODELVIEW);
    clear();
    glEnable(GL_FOG);
    const GLfloat fogc[4] = { 0, 0, 1, 1 };
    glFogfv(GL_FOG_COLOR, fogc);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0);
    glFogf(GL_FOG_END, 10);
    glColor3f(1, 0, 0);
    glBegin(GL_QUADS);
    glVertex3f(0, 0, -5); glVertex3f(8, 0, -5); glVertex3f(8, 8, -5); glVertex3f(0, 8, -5);
    glEnd();
    glFogi(GL_FOG_MODE, GL_EXP);
    glFogf(GL_FOG_DENSITY, 0.1f);
    glBegin(GL_QUADS);
    glVertex3f(10, 0, -5); glVertex3f(18, 0, -5); glVertex3f(18, 8, -5); glVertex3f(10, 8, -5);
    glEnd();
    glDisable(GL_FOG);
    grab(ctx);
    float fe = expf(-0.5f);
    check(near_color(at(4, 4), 0.5f, 0, 0.5f, 1), "fog GL_LINEAR: half way to the fog colour");
    check(near_color(at(14, 4), fe, 0, 1 - fe, 1), "fog GL_EXP: e^(-density * distance)");
    glColor3f(1, 1, 1);

    /* glPolygonOffset: the same quad again fails GL_LESS, unless pulled
       nearer by one depth unit. */
    pixel_space();
    clear();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glColor3f(0, 1, 0);
    solid(0, 0, 8, 8);
    solid(10, 0, 18, 8);
    glColor3f(1, 0, 0);
    solid(0, 0, 8, 8);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0, -1);
    solid(10, 0, 18, 8);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_DEPTH_TEST);
    grab(ctx);
    check(at(4, 4) == 0x00FF00 && at(14, 4) == 0xFF0000, "glPolygonOffset: one unit nearer wins");

    /* Line stipple 0x00FF: 8 pixels on, 8 off (bit 0 first). */
    clear();
    glColor3f(1, 1, 1);
    glEnable(GL_LINE_STIPPLE);
    glLineStipple(1, 0x00FF);
    glBegin(GL_LINES);
    glVertex2f(0, 5.5f); glVertex2f(32, 5.5f);
    glEnd();
    glDisable(GL_LINE_STIPPLE);
    grab(ctx);
    check(at(0, 5) && at(7, 5) && !at(8, 5) && !at(15, 5) && at(16, 5) && count_lit() == 16,
          "glLineStipple: the pattern along the line");

    /* Polygon stipple: every other row empty. */
    static GLubyte mask[32 * 4];
    for (int r = 0; r < 32; r++)
        memset(&mask[r * 4], (r & 1) ? 0x00 : 0xFF, 4);
    clear();
    glEnable(GL_POLYGON_STIPPLE);
    glPolygonStipple(mask);
    solid(0, 0, 8, 8);
    glDisable(GL_POLYGON_STIPPLE);
    grab(ctx);
    check(at(3, 0) && !at(3, 1) && at(3, 2) && count_lit() == 32, "glPolygonStipple: rows with holes");
}

/* ---- pixel rectangles -------------------------------------------------- */

static void test_pixels(LGLcontext *ctx)
{
    pixel_space();
    clear();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    /* glDrawPixels at the raster position (5, 5); bottom row first. */
    static const GLubyte img[2 * 2 * 3] = { 255, 0, 0,  0, 255, 0,  0, 0, 255,  255, 255, 255 };
    glRasterPos2i(5, 5);
    glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, img);
    grab(ctx);
    check(at(5, 5) == 0xFF0000 && at(6, 5) == 0x00FF00 && at(5, 6) == 0x0000FF &&
          at(6, 6) == 0xFFFFFF && count_lit() == 4, "glDrawPixels at the raster position");

    /* glReadPixels gives the same bytes back. */
    GLubyte rd[2 * 2 * 3];
    glReadPixels(5, 5, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, rd);
    check(memcmp(rd, img, sizeof rd) == 0, "glReadPixels reads them back");

    /* glPixelZoom 2: each pixel 2 x 2. */
    clear();
    glPixelZoom(2, 2);
    glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, img);
    glPixelZoom(1, 1);
    grab(ctx);
    check(at(5, 5) == 0xFF0000 && at(6, 6) == 0xFF0000 && at(7, 5) == 0x00FF00 &&
          at(8, 8) == 0xFFFFFF && count_lit() == 16, "glPixelZoom 2: four pixels each");

    /* glCopyPixels: the 2 x 2 block copied to (20, 20). */
    clear();
    glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, img);
    glRasterPos2i(20, 20);
    glCopyPixels(5, 5, 2, 2, GL_COLOR);
    grab(ctx);
    check(at(20, 20) == 0xFF0000 && at(21, 21) == 0xFFFFFF && count_lit() == 8, "glCopyPixels");

    /* glPixelTransfer: red scaled by 0.5 on the way in. */
    clear();
    glPixelTransferf(GL_RED_SCALE, 0.5f);
    glRasterPos2i(5, 5);
    glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, img);
    glPixelTransferf(GL_RED_SCALE, 1);
    grab(ctx);
    check(near_int(at(5, 5), 128, 0, 0), "glPixelTransfer GL_RED_SCALE");

    /* glBitmap: 0xA5 = 10100101, the first bit leftmost; set bits get the
       raster colour (the current colour at glRasterPos). The position
       moves by xmove. */
    clear();
    glColor3f(0, 1, 0);
    glRasterPos2i(10, 10);
    glColor3f(1, 0, 0);     /* too late: the raster colour is green */
    static const GLubyte bits[1] = { 0xA5 };
    glBitmap(8, 1, 0, 0, 9, 0, bits);
    GLfloat rp[4];
    glGetFloatv(GL_CURRENT_RASTER_POSITION, rp);
    grab(ctx);
    check(at(10, 10) == 0x00FF00 && !at(11, 10) && at(12, 10) && at(17, 10) && count_lit() == 4,
          "glBitmap draws the set bits in the raster colour");
    check(rp[0] == 19 && rp[1] == 10, "glBitmap moves the raster position");

    /* A raster position outside the view is invalid: nothing drawn. */
    clear();
    glRasterPos2i(-10, 5);
    GLboolean valid = GL_TRUE;
    glGetBooleanv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    glDrawPixels(2, 2, GL_RGB, GL_UNSIGNED_BYTE, img);
    grab(ctx);
    check(!valid && count_lit() == 0, "an invalid raster position draws nothing");

    /* Depth read back as floats. */
    glClearDepth(0.25);
    glClear(GL_DEPTH_BUFFER_BIT);
    GLfloat z = 0;
    glReadPixels(3, 3, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
    check(z == 0.25f, "glReadPixels GL_DEPTH_COMPONENT");

    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glColor3f(1, 1, 1);
}

/* ---- lighting and clip planes ------------------------------------------ */

/* A small quad at (x, y) with normal n, lit. */
static void lit_quad(float x, float y, float nx, float ny, float nz)
{
    glNormal3f(nx, ny, nz);
    solid(x, y, x + 4, y + 4);
}

static void material4(GLenum pname, float r, float g, float b, float a)
{
    const GLfloat v[4] = { r, g, b, a };
    glMaterialfv(GL_FRONT_AND_BACK, pname, v);
}

static void light4(GLenum pname, float x, float y, float z, float w)
{
    const GLfloat v[4] = { x, y, z, w };
    glLightfv(GL_LIGHT0, pname, v);
}

static void test_lighting(LGLcontext *ctx)
{
    pixel_space();
    clear();
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const GLfloat black[4] = { 0, 0, 0, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, black);
    material4(GL_AMBIENT, 0, 0, 0, 1);
    material4(GL_DIFFUSE, 1, 0, 0, 1);

    /* Diffuse, light along +z (the default light 0 at infinity): n . L
       is 1 facing it, cos 60 = 0.5 tilted by 60 degrees. */
    lit_quad(0, 0, 0, 0, 1);
    lit_quad(10, 0, 0, sqrtf(3) / 2, 0.5f);
    /* Facing away: nothing (no ambient). */
    lit_quad(20, 0, 0, 0, -1);
    grab(ctx);
    check(near_int(at(1, 1), 255, 0, 0) && near_int(at(11, 1), 128, 0, 0) && at(21, 1) == 0,
          "lighting: diffuse is n . L");

    /* Specular only: light from 60 degrees, H = (0, .866, 1.5) / sqrt 3,
       n . H = cos 30; with shininess 8: 0.75^4 = 0.3164. */
    clear();
    material4(GL_DIFFUSE, 0, 0, 0, 1);
    material4(GL_SPECULAR, 0, 1, 0, 1);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 8);
    light4(GL_POSITION, 0, sqrtf(3) / 2, 0.5f, 0);
    lit_quad(0, 0, 0, 0, 1);
    grab(ctx);
    check(near_int(at(1, 1), 0, 81, 0), "lighting: specular is (n . H)^shininess");
    material4(GL_SPECULAR, 0, 0, 0, 1);

    /* Ambient and emission: model ambient 0.2 times material ambient 1,
       plus an emission of blue 0.5. */
    clear();
    glDisable(GL_LIGHT0);
    const GLfloat grey[4] = { 0.2f, 0.2f, 0.2f, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, grey);
    material4(GL_AMBIENT, 1, 1, 1, 1);
    material4(GL_EMISSION, 0, 0, 0.5f, 1);
    lit_quad(0, 0, 0, 0, 1);
    grab(ctx);
    check(near_int(at(1, 1), 51, 51, 51 + 128), "lighting: model ambient and emission");
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, black);
    material4(GL_AMBIENT, 0, 0, 0, 1);
    material4(GL_EMISSION, 0, 0, 0, 1);
    glEnable(GL_LIGHT0);

    /* A point light 100 above (16, 16), constant attenuation 2: n . L is
       almost 1 (0.9999), halved. */
    clear();
    material4(GL_DIFFUSE, 1, 1, 1, 1);
    light4(GL_POSITION, 16, 16, 100, 1);
    glLightf(GL_LIGHT0, GL_CONSTANT_ATTENUATION, 2);
    lit_quad(14, 14, 0, 0, 1);
    grab(ctx);
    check(near_int(at(15, 15), 128, 128, 128), "lighting: attenuation 1 / constant");
    glLightf(GL_LIGHT0, GL_CONSTANT_ATTENUATION, 1);

    /* A spotlight 10 above (16, 16) pointing down, cutoff 30 degrees:
       under it lit; at (42, 18), 26 away, 69 degrees off its axis: dark. */
    clear();
    light4(GL_POSITION, 16, 16, 10, 1);
    light4(GL_SPOT_DIRECTION, 0, 0, -1, 0);
    glLightf(GL_LIGHT0, GL_SPOT_CUTOFF, 30);
    lit_quad(14, 14, 0, 0, 1);
    lit_quad(40, 16, 0, 0, 1);
    glLightf(GL_LIGHT0, GL_SPOT_CUTOFF, 180);
    grab(ctx);
    check(at(15, 15) != 0 && at(41, 17) == 0, "lighting: a spotlight's cone");

    /* Colour material: glColor sets the diffuse colour. */
    clear();
    light4(GL_POSITION, 0, 0, 1, 0);
    glColorMaterial(GL_FRONT_AND_BACK, GL_DIFFUSE);
    glEnable(GL_COLOR_MATERIAL);
    glColor3f(0, 1, 0);
    lit_quad(0, 0, 0, 0, 1);
    glDisable(GL_COLOR_MATERIAL);
    GLfloat dif[4];
    glGetMaterialfv(GL_FRONT, GL_DIFFUSE, dif);
    grab(ctx);
    check(at(1, 1) == 0x00FF00 && dif[1] == 1 && dif[0] == 0,
          "GL_COLOR_MATERIAL: glColor becomes the diffuse material");
    glColor3f(1, 1, 1);

    /* Two-sided: a clockwise (back-facing) quad whose normal points away
       from the light. One-sided it is dark; two-sided its back is lit
       with the normal reversed and the back material (blue). */
    material4(GL_DIFFUSE, 1, 0, 0, 1);
    const GLfloat blue[4] = { 0, 0, 1, 1 };
    glMaterialfv(GL_BACK, GL_DIFFUSE, blue);
    clear();
    for (int two = 0; two < 2; two++) {
        glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, two);
        glNormal3f(0, 0, -1);
        float x = two ? 10.0f : 0.0f;
        glBegin(GL_QUADS);
        glVertex2f(x, 0); glVertex2f(x, 4); glVertex2f(x + 4, 4); glVertex2f(x + 4, 0);
        glEnd();
    }
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, 0);
    grab(ctx);
    check(at(1, 1) == 0 && at(11, 1) == 0x0000FF, "two-sided lighting: the back material, normal reversed");

    /* Scaling by 2 shortens the eye normal to 0.5 (normals go through the
       inverse matrix); GL_NORMALIZE makes it unit length again. */
    clear();
    material4(GL_DIFFUSE, 1, 1, 1, 1);
    glPushMatrix();
    glScalef(2, 2, 2);
    lit_quad(0, 0, 0, 0, 1);
    glEnable(GL_NORMALIZE);
    lit_quad(10, 0, 0, 0, 1);
    glDisable(GL_NORMALIZE);
    glPopMatrix();
    grab(ctx);
    check(near_int(at(1, 1), 128, 128, 128) && at(21, 1) == 0xFFFFFF, "GL_NORMALIZE after a scale");

    /* glLight GL_POSITION goes through the modelview matrix. */
    glPushMatrix();
    glLoadIdentity();
    glTranslatef(1, 2, 3);
    light4(GL_POSITION, 0, 0, 0, 1);
    glPopMatrix();
    GLfloat lp[4];
    glGetLightfv(GL_LIGHT0, GL_POSITION, lp);
    check(lp[0] == 1 && lp[1] == 2 && lp[2] == 3 && lp[3] == 1, "glLight position in eye coordinates");
    light4(GL_POSITION, 0, 0, 1, 0);

    glDisable(GL_LIGHT0);
    glDisable(GL_LIGHTING);
    material4(GL_DIFFUSE, 0.8f, 0.8f, 0.8f, 1);
    material4(GL_AMBIENT, 0.2f, 0.2f, 0.2f, 1);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, grey);

    /* A clip plane x >= 16: only the right half of a 32 x 8 quad. */
    clear();
    const GLdouble plane[4] = { 1, 0, 0, -16 };
    glClipPlane(GL_CLIP_PLANE0, plane);
    glEnable(GL_CLIP_PLANE0);
    solid(0, 0, 32, 8);
    glDisable(GL_CLIP_PLANE0);
    grab(ctx);
    check(count_lit() == 16 * 8 && at(16, 0) && !at(15, 0), "glClipPlane cuts at x = 16");

    /* glRect, and glDrawBuffer(GL_NONE) drawing nothing. */
    clear();
    glRectf(2, 2, 6, 6);
    glDrawBuffer(GL_NONE);
    glRectf(20, 20, 30, 30);
    glDrawBuffer(GL_BACK);
    grab(ctx);
    check(count_lit() == 16 && at(2, 2) && at(5, 5), "glRect; glDrawBuffer(GL_NONE) draws nothing");
}

/* ---- display lists ----------------------------------------------------- */

static int feq(float a, float b)
{
    return fabsf(a - b) < 1e-3f;
}

static void test_lists(LGLcontext *ctx)
{
    pixel_space();
    clear();
    GLuint base = glGenLists(4);
    check(base != 0 && glIsList(base) && glIsList(base + 3) && !glIsList(base + 4),
          "glGenLists: four empty lists");

    /* GL_COMPILE records, draws nothing, changes no state. */
    glColor3f(0, 0, 1);
    glNewList(base, GL_COMPILE);
    GLint idx = 0, mode = 0;
    glGetIntegerv(GL_LIST_INDEX, &idx);
    glGetIntegerv(GL_LIST_MODE, &mode);
    glColor3f(1, 0, 0);
    solid(0, 0, 8, 8);
    glEndList();
    grab(ctx);
    GLfloat cur[4];
    glGetFloatv(GL_CURRENT_COLOR, cur);
    check(count_lit() == 0 && cur[0] == 0 && cur[2] == 1 && idx == (GLint)base && mode == GL_COMPILE,
          "GL_COMPILE: recorded, nothing drawn, no state changed");

    glCallList(base);
    grab(ctx);
    check(count_lit() == 64 && near_color(at(0, 0), 1, 0, 0, 0), "glCallList draws it");

    /* A list calling a list, with a transform in it. */
    glNewList(base + 1, GL_COMPILE);
    glTranslatef(16, 0, 0);
    glCallList(base);
    glEndList();
    clear();
    glCallList(base + 1);
    grab(ctx);
    GLfloat mv[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    check(count_lit() == 64 && at(16, 0) && !at(0, 0) && mv[12] == 16,
          "nested lists; the transform in a list applies");
    glLoadIdentity();

    /* GL_COMPILE_AND_EXECUTE draws now, and again when called. */
    clear();
    glNewList(base + 2, GL_COMPILE_AND_EXECUTE);
    glColor3f(0, 1, 0);
    solid(32, 32, 40, 40);
    glEndList();
    grab(ctx);
    int now = count_lit() == 64 && near_color(at(32, 32), 0, 1, 0, 0);
    clear();
    glCallList(base + 2);
    grab(ctx);
    check(now && count_lit() == 64, "GL_COMPILE_AND_EXECUTE: drawn now and when called");

    /* glCallLists: offsets from glListBase. */
    clear();
    glListBase(base);
    const GLubyte ids[2] = { 2, 0 };
    glCallLists(2, GL_UNSIGNED_BYTE, ids);
    glListBase(0);
    grab(ctx);
    check(count_lit() == 128 && at(0, 0) && at(32, 32), "glCallLists with glListBase");

    /* Vertex arrays are read when the list is made. */
    GLfloat va[8] = { 0, 0, 8, 0, 8, 8, 0, 8 };
    glVertexPointer(2, GL_FLOAT, 0, va);
    glEnableClientState(GL_VERTEX_ARRAY);
    glNewList(base + 3, GL_COMPILE);
    glDrawArrays(GL_QUADS, 0, 4);
    glEndList();
    for (int i = 0; i < 8; i++)
        va[i] += 48;
    clear();
    glCallList(base + 3);
    glDisableClientState(GL_VERTEX_ARRAY);
    grab(ctx);
    check(count_lit() == 64 && at(0, 0) && !at(48, 48), "glDrawArrays in a list: the values at compile time");

    /* An image is copied when the list is made, as the unpack state of
       that moment lays it out: skip one pixel of a green-red-red row. */
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GLubyte img[12] = { 0, 255, 0, 255,  255, 0, 0, 255,  255, 0, 0, 255 };
    GLuint tl = glGenLists(1);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 1);
    glNewList(tl, GL_COMPILE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    glEndList();
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    memset(img, 0, sizeof img);
    glCallList(tl);
    clear();
    glColor3f(1, 1, 1);
    glEnable(GL_TEXTURE_2D);
    tquad(0, 0, 8, 8, 1, 1);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tex);
    grab(ctx);
    check(near_color(at(1, 1), 1, 0, 0, 0) && near_color(at(6, 6), 1, 0, 0, 0),
          "glTexImage2D in a list: copied with its unpack state");

    /* Errors come when the list runs, not when it is made. */
    glNewList(tl, GL_COMPILE);
    glShadeModel(0x1234);
    glEndList();
    GLenum at_compile = glGetError();
    glCallList(tl);
    check(at_compile == GL_NO_ERROR && glGetError() == GL_INVALID_ENUM,
          "an error in a list comes when it runs");

    glEndList();
    GLenum e1 = glGetError();
    glNewList(0, GL_COMPILE);
    GLenum e2 = glGetError();
    glNewList(tl, GL_COMPILE);
    glNewList(tl, GL_COMPILE);
    GLenum e3 = glGetError();
    glEndList();
    check(e1 == GL_INVALID_OPERATION && e2 == GL_INVALID_VALUE && e3 == GL_INVALID_OPERATION,
          "glEndList without glNewList, list 0, glNewList inside a list: errors");

    glDeleteLists(base, 4);
    glDeleteLists(tl, 1);
    check(!glIsList(base) && !glIsList(base + 3) && !glIsList(tl), "glDeleteLists");
    glColor3f(1, 1, 1);
}

/* ---- attribute stacks -------------------------------------------------- */

static void test_attrib(void)
{
    /* Only the groups named come back. */
    glBlendFunc(GL_ONE, GL_ZERO);
    glClearColor(0, 0, 0, 0);
    glPushAttrib(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_CURRENT_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glClearColor(1, 0, 0, 1);
    glColor3f(0, 1, 0);
    glDepthFunc(GL_ALWAYS);
    glPopAttrib();
    GLint src, dst, depth_func;
    GLfloat cc[4], cur[4];
    glGetIntegerv(GL_BLEND_SRC, &src);
    glGetIntegerv(GL_BLEND_DST, &dst);
    glGetIntegerv(GL_DEPTH_FUNC, &depth_func);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
    glGetFloatv(GL_CURRENT_COLOR, cur);
    check(!glIsEnabled(GL_BLEND) && src == GL_ONE && dst == GL_ZERO && cc[0] == 0 &&
          cur[0] == 1 && cur[1] == 1 && depth_func == GL_ALWAYS,
          "glPopAttrib restores the groups pushed, only those");
    glDepthFunc(GL_LESS);

    /* Lighting, transform and viewport groups. */
    glPushAttrib(GL_LIGHTING_BIT | GL_TRANSFORM_BIT | GL_VIEWPORT_BIT);
    const GLfloat green[4] = { 0, 1, 0, 1 };
    glLightfv(GL_LIGHT0, GL_DIFFUSE, green);
    glMatrixMode(GL_PROJECTION);
    glViewport(1, 2, 3, 4);
    glPopAttrib();
    GLfloat dif[4];
    GLint mm, vp[4];
    glGetLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glGetIntegerv(GL_MATRIX_MODE, &mm);
    glGetIntegerv(GL_VIEWPORT, vp);
    check(dif[0] == 1 && mm == GL_MODELVIEW && vp[2] == W, "lighting, transform, viewport groups");

    /* Textures: the binding and the bound object's parameters. */
    GLuint t[2];
    glGenTextures(2, t);
    glBindTexture(GL_TEXTURE_2D, t[0]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glPushAttrib(GL_TEXTURE_BIT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glPopAttrib();
    GLint bound, minf;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minf);
    check(bound == (GLint)t[0] && minf == GL_NEAREST, "texture group: binding and parameters");
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(2, t);

    /* The stack is 16 deep. */
    GLint max = 0;
    glGetIntegerv(GL_MAX_ATTRIB_STACK_DEPTH, &max);
    for (int i = 0; i < max; i++)
        glPushAttrib(GL_ALL_ATTRIB_BITS);
    int ok = glGetError() == GL_NO_ERROR;
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    ok = ok && glGetError() == GL_STACK_OVERFLOW;
    for (int i = 0; i < max; i++)
        glPopAttrib();
    ok = ok && glGetError() == GL_NO_ERROR;
    glPopAttrib();
    check(ok && max == 16 && glGetError() == GL_STACK_UNDERFLOW, "attribute stack overflow and underflow");

    /* Client state. */
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT | GL_CLIENT_VERTEX_ARRAY_BIT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glEnableClientState(GL_COLOR_ARRAY);
    glPopClientAttrib();
    GLint align;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    check(align == 4 && !glIsEnabled(GL_COLOR_ARRAY), "glPushClientAttrib/glPopClientAttrib");

    /* glPushAttrib in a display list. */
    GLuint l = glGenLists(1);
    glNewList(l, GL_COMPILE);
    glPushAttrib(GL_CURRENT_BIT);
    glColor3f(1, 0, 0);
    glPopAttrib();
    glEndList();
    glCallList(l);
    glDeleteLists(l, 1);
    glGetFloatv(GL_CURRENT_COLOR, cur);
    check(cur[1] == 1, "glPushAttrib/glPopAttrib in a display list");
}

/* ---- selection and feedback -------------------------------------------- */

static void test_select(LGLcontext *ctx)
{
    pixel_space();
    clear();
    GLuint buf[32];
    glSelectBuffer(32, buf);
    glRenderMode(GL_SELECT);
    glInitNames();
    glPushName(1);
    solid(0, 0, 8, 8);                  /* z 0: window depth 0.5 */
    glLoadName(2);
    solid(100, 0, 110, 8);              /* outside: no hit */
    glLoadName(3);
    glBegin(GL_TRIANGLES);              /* eye z -0.5: window depth 0.75 */
    glVertex3f(0, 0, -0.5f); glVertex3f(8, 0, -0.5f); glVertex3f(0, 8, -0.5f);
    glEnd();
    GLint hits = glRenderMode(GL_RENDER);
    grab(ctx);
    const double half = 0.5 * 4294967295.0, three_q = 0.75 * 4294967295.0;
    check(hits == 2 && buf[0] == 1 && fabs(buf[1] - half) < 1024 && fabs(buf[2] - half) < 1024 &&
          buf[3] == 1 && buf[4] == 1 && fabs(buf[5] - three_q) < 1024 && buf[7] == 3,
          "selection: two hit records, names and depths");
    check(count_lit() == 0, "selection draws nothing");

    glSelectBuffer(3, buf);
    glRenderMode(GL_SELECT);
    glInitNames();
    glPushName(9);
    solid(0, 0, 8, 8);
    check(glRenderMode(GL_RENDER) == -1, "a full selection buffer: glRenderMode returns -1");

    /* Feedback: tokens and window coordinates. */
    GLfloat fb[64];
    glFeedbackBuffer(64, GL_2D, fb);
    glRenderMode(GL_FEEDBACK);
    glBegin(GL_POINTS);
    glVertex2f(10.5f, 20.5f);
    glEnd();
    glPassThrough(7);
    glBegin(GL_LINES);
    glVertex2f(1, 2); glVertex2f(3, 4);
    glEnd();
    GLint n = glRenderMode(GL_RENDER);
    check(n == 10 && fb[0] == GL_POINT_TOKEN && feq(fb[1], 10.5f) && feq(fb[2], 20.5f) &&
          fb[3] == GL_PASS_THROUGH_TOKEN && fb[4] == 7 && fb[5] == GL_LINE_RESET_TOKEN &&
          feq(fb[6], 1) && feq(fb[7], 2) && feq(fb[8], 3) && feq(fb[9], 4),
          "feedback GL_2D: a point, a pass-through, a line");

    glFeedbackBuffer(64, GL_3D_COLOR, fb);
    glRenderMode(GL_FEEDBACK);
    glColor3f(1, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(0, 0); glVertex2f(10, 0); glVertex2f(0, 10);
    glEnd();
    glColor3f(1, 1, 1);
    n = glRenderMode(GL_RENDER);
    check(n == 23 && fb[0] == GL_POLYGON_TOKEN && fb[1] == 3 && feq(fb[4], 0.5f) &&
          fb[5] == 1 && fb[6] == 0 && feq(fb[9], 10) && feq(fb[17], 10),
          "feedback GL_3D_COLOR: a polygon with depth and colour");

    glFeedbackBuffer(64, GL_2D, fb);
    glRenderMode(GL_FEEDBACK);
    glRasterPos2f(5, 6);
    const GLubyte one[4] = { 0xFF, 0, 0, 0 };
    glBitmap(1, 1, 0, 0, 2, 0, one);
    glBitmap(1, 1, 0, 0, 0, 0, one);
    n = glRenderMode(GL_RENDER);
    check(n == 6 && fb[0] == GL_BITMAP_TOKEN && feq(fb[1], 5) && feq(fb[2], 6) && feq(fb[4], 7),
          "feedback: glBitmap tokens; the raster position still moves");
}

/* ---- evaluators -------------------------------------------------------- */

static void test_eval(LGLcontext *ctx)
{
    pixel_space();
    GLfloat fb[64];

    /* A quadratic curve: at t = 1/2, P0/4 + P1/2 + P2/4. */
    GLfloat curve[9] = { 0, 0, 0,  10, 20, 0,  20, 0, 0 };
    glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 3, curve);
    glEnable(GL_MAP1_VERTEX_3);
    glFeedbackBuffer(64, GL_2D, fb);
    glRenderMode(GL_FEEDBACK);
    glBegin(GL_POINTS);
    glEvalCoord1f(0.5f);
    glEnd();
    GLint n = glRenderMode(GL_RENDER);
    check(n == 3 && feq(fb[1], 10) && feq(fb[2], 10), "glMap1 GL_MAP1_VERTEX_3: a Bezier curve");

    /* glMapGrid1 + glEvalMesh1: five points, the last at the end. */
    glMapGrid1f(4, 0, 1);
    glRenderMode(GL_FEEDBACK);
    glEvalMesh1(GL_POINT, 0, 4);
    n = glRenderMode(GL_RENDER);
    check(n == 15 && feq(fb[13], 20) && feq(fb[14], 0) && feq(fb[4], 5) && feq(fb[5], 7.5f),
          "glMapGrid1 + glEvalMesh1");

    /* A colour map: used for the vertex, the current colour stays. */
    const GLfloat cols[8] = { 1, 0, 0, 1,  0, 0, 1, 1 };
    glMap1f(GL_MAP1_COLOR_4, 0, 1, 4, 2, cols);
    glEnable(GL_MAP1_COLOR_4);
    glFeedbackBuffer(64, GL_3D_COLOR, fb);
    glRenderMode(GL_FEEDBACK);
    glBegin(GL_POINTS);
    glEvalCoord1f(0.5f);
    glEnd();
    n = glRenderMode(GL_RENDER);
    GLfloat cur[4];
    glGetFloatv(GL_CURRENT_COLOR, cur);
    check(n == 8 && feq(fb[4], 0.5f) && feq(fb[5], 0) && feq(fb[6], 0.5f) && cur[0] == 1 && cur[2] == 1,
          "GL_MAP1_COLOR_4 colours the vertex; the current colour stays");
    glDisable(GL_MAP1_COLOR_4);

    GLint order;
    GLfloat dom[2], coeff[9];
    glGetMapiv(GL_MAP1_VERTEX_3, GL_ORDER, &order);
    glGetMapfv(GL_MAP1_VERTEX_3, GL_DOMAIN, dom);
    glGetMapfv(GL_MAP1_VERTEX_3, GL_COEFF, coeff);
    check(order == 3 && dom[0] == 0 && dom[1] == 1 && !memcmp(coeff, curve, sizeof coeff),
          "glGetMap: order, domain, control points");

    /* glMap1 in a list keeps its control points. */
    GLuint l = glGenLists(1);
    glNewList(l, GL_COMPILE);
    glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 3, curve);
    glEndList();
    const GLfloat line[6] = { 0, 0, 0,  1, 1, 0 };
    glMap1f(GL_MAP1_VERTEX_3, 0, 1, 3, 2, line);
    curve[4] = 99;
    glCallList(l);
    glDeleteLists(l, 1);
    glGetMapiv(GL_MAP1_VERTEX_3, GL_ORDER, &order);
    glGetMapfv(GL_MAP1_VERTEX_3, GL_COEFF, coeff);
    check(order == 3 && coeff[4] == 20, "glMap1 in a display list: the points of that moment");
    glDisable(GL_MAP1_VERTEX_3);

    /* A flat bilinear patch 20 x 20 filled by glEvalMesh2. */
    const GLfloat patch[12] = { 0, 0, 0,  0, 20, 0,  20, 0, 0,  20, 20, 0 };
    glMap2f(GL_MAP2_VERTEX_3, 0, 1, 6, 2, 0, 1, 3, 2, patch);
    glEnable(GL_MAP2_VERTEX_3);
    glMapGrid2f(4, 0, 1, 4, 0, 1);
    clear();
    glEvalMesh2(GL_FILL, 0, 4, 0, 4);
    grab(ctx);
    check(count_lit() == 400 && at(0, 0) && at(19, 19) && !at(20, 20), "glMap2 + glEvalMesh2 GL_FILL");

    /* GL_AUTO_NORMAL: the patch's normal (0, 0, 1) faces the light, the
       current normal (0, 0, -1) would not. */
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const GLfloat black[4] = { 0, 0, 0, 1 }, red[4] = { 1, 0, 0, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, black);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, black);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, red);
    glNormal3f(0, 0, -1);
    glEnable(GL_AUTO_NORMAL);
    clear();
    glEvalMesh2(GL_FILL, 0, 4, 0, 4);
    grab(ctx);
    GLfloat nrm[3];
    glGetFloatv(GL_CURRENT_NORMAL, nrm);
    check(near_color(at(10, 10), 1, 0, 0, 1) && nrm[2] == -1, "GL_AUTO_NORMAL: the analytic normal");
    glDisable(GL_AUTO_NORMAL);
    glDisable(GL_LIGHTING);
    glDisable(GL_LIGHT0);
    glDisable(GL_MAP2_VERTEX_3);
    glNormal3f(0, 0, 1);
    const GLfloat dif[4] = { 0.8f, 0.8f, 0.8f, 1 }, amb[4] = { 0.2f, 0.2f, 0.2f, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, dif);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, amb);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
}

/* ---- GLU --------------------------------------------------------------- */

static GLenum quad_error;
static void GLAPIENTRY on_quad_error(GLenum e)
{
    quad_error = e;
}

static void test_glu(LGLcontext *ctx)
{
    /* gluPerspective(90, 1, 1, 10): cot 45 = 1. */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(90, 1, 1, 10);
    GLfloat m[16];
    glGetFloatv(GL_PROJECTION_MATRIX, m);
    check(feq(m[0], 1) && feq(m[5], 1) && feq(m[10], -11.0f / 9) && m[11] == -1 &&
          feq(m[14], -20.0f / 9), "gluPerspective");

    /* gluLookAt from (5, 0, 0) at the origin: the origin is 5 ahead, and
       world +z is to the left (eye x -1). */
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gluLookAt(5, 0, 0, 0, 0, 0, 0, 1, 0);
    glGetFloatv(GL_MODELVIEW_MATRIX, m);
    check(feq(m[12], 0) && feq(m[13], 0) && feq(m[14], -5) && feq(m[8], -1) && feq(m[5], 1),
          "gluLookAt");

    /* gluProject and gluUnProject, in pixel space. */
    pixel_space();
    GLdouble mv[16], pr[16], wx, wy, wz, ox, oy, oz;
    GLint vp[4];
    glGetDoublev(GL_MODELVIEW_MATRIX, mv);
    glGetDoublev(GL_PROJECTION_MATRIX, pr);
    glGetIntegerv(GL_VIEWPORT, vp);
    int ok = gluProject(10, 20, 0, mv, pr, vp, &wx, &wy, &wz) &&
             gluUnProject(10, 20, 0.25, mv, pr, vp, &ox, &oy, &oz);
    check(ok && fabs(wx - 10) < 1e-4 && fabs(wy - 20) < 1e-4 && fabs(wz - 0.5) < 1e-6 &&
          fabs(ox - 10) < 1e-4 && fabs(oy - 20) < 1e-4 && fabs(oz - 0.5) < 1e-4,
          "gluProject and gluUnProject");

    /* gluPickMatrix: only what is under a 2 x 2 box at (4, 4) is hit. */
    GLuint buf[16];
    glSelectBuffer(16, buf);
    glRenderMode(GL_SELECT);
    glInitNames();
    glPushName(0);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPickMatrix(4, 4, 2, 2, vp);
    glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadName(1);
    solid(0, 0, 8, 8);
    glLoadName(2);
    solid(20, 20, 28, 28);
    GLint hits = glRenderMode(GL_RENDER);
    check(hits == 1 && buf[3] == 1, "gluPickMatrix picks what is under the box");
    pixel_space();

    /* gluScaleImage: a 2 x 2 average, a 1 x 1 repeated. */
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const GLubyte in4[12] = { 0, 0, 0,  255, 0, 0,  0, 255, 0,  255, 255, 0 };
    GLubyte one[3], four[12];
    const GLubyte px[3] = { 10, 20, 30 };
    int r1 = gluScaleImage(GL_RGB, 2, 2, GL_UNSIGNED_BYTE, in4, 1, 1, GL_UNSIGNED_BYTE, one);
    int r2 = gluScaleImage(GL_RGB, 1, 1, GL_UNSIGNED_BYTE, px, 2, 2, GL_UNSIGNED_BYTE, four);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    check(r1 == 0 && r2 == 0 && one[0] == 128 && one[1] == 128 && one[2] == 0 &&
          four[9] == 10 && four[10] == 20 && four[11] == 30, "gluScaleImage down and up");
    check(gluScaleImage(GL_RGB, 1, 1, 0x1234, px, 1, 1, GL_UNSIGNED_BYTE, one) == GLU_INVALID_ENUM,
          "gluScaleImage with a bad type: GLU_INVALID_ENUM");

    /* gluBuild2DMipmaps: a 4 x 4 red/blue checkerboard down to one purple
       texel; a 3 x 3 image becomes 2 x 2 first. */
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    GLubyte chk[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        int red = ((i % 4) + (i / 4)) & 1;
        chk[i * 4 + 0] = red ? 255 : 0;
        chk[i * 4 + 1] = 0;
        chk[i * 4 + 2] = red ? 0 : 255;
        chk[i * 4 + 3] = 255;
    }
    int rb = gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGBA, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, chk);
    GLint w2 = 0, w0 = 0, w1 = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 2, GL_TEXTURE_WIDTH, &w2);
    GLubyte top[4];
    glGetTexImage(GL_TEXTURE_2D, 2, GL_RGBA, GL_UNSIGNED_BYTE, top);
    check(rb == 0 && w2 == 1 && abs(top[0] - 128) <= 1 && top[1] == 0 && abs(top[2] - 128) <= 1,
          "gluBuild2DMipmaps: levels down to 1 x 1, box filtered");
    rb = gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGBA, 3, 3, GL_RGBA, GL_UNSIGNED_BYTE, chk);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w0);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 1, GL_TEXTURE_WIDTH, &w1);
    check(rb == 0 && w0 == 2 && w1 == 1, "gluBuild2DMipmaps scales to a power of two");
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(1, &t);

    /* Quadrics, centred at (32, 32). A 32-sided disk of radius 10 covers
       16 * 100 * sin(2 pi / 32) = 312 pixels. */
    GLUquadric *q = gluNewQuadric();
    gluQuadricCallback(q, GLU_ERROR, (_GLUfuncptr)on_quad_error);
    glTranslatef(32, 32, 0);
    clear();
    gluDisk(q, 0, 10, 32, 1);
    grab(ctx);
    int fill = count_lit();
    check(fill >= 300 && fill <= 325 && at(32, 32) && !at(43, 32), "gluDisk");

    /* GLU_LINE with 8 slices: the rim and 8 spokes, the space between
       them empty (at (1.5, 4.5) from the centre, between the spokes at 0
       and 45 degrees). */
    clear();
    gluQuadricDrawStyle(q, GLU_LINE);
    gluDisk(q, 0, 10, 8, 1);
    gluQuadricDrawStyle(q, GLU_FILL);
    grab(ctx);
    int lines = count_lit();
    check(lines > 0 && lines < fill && !at(33, 36), "gluQuadricDrawStyle GLU_LINE");

    /* GLU_INSIDE turns the disk away: culled. */
    clear();
    glEnable(GL_CULL_FACE);
    gluQuadricOrientation(q, GLU_INSIDE);
    gluDisk(q, 0, 10, 32, 1);
    gluQuadricOrientation(q, GLU_OUTSIDE);
    grab(ctx);
    int inside = count_lit();
    clear();
    gluDisk(q, 0, 10, 32, 1);
    glDisable(GL_CULL_FACE);
    grab(ctx);
    check(inside == 0 && count_lit() == fill, "gluQuadricOrientation: GLU_INSIDE faces the other way");

    /* Texture coordinates: the disk's last vertex is its centre, (1/2, 1/2). */
    gluQuadricTexture(q, GL_TRUE);
    gluDisk(q, 0, 10, 8, 1);
    gluQuadricTexture(q, GL_FALSE);
    GLfloat tc[4];
    glGetFloatv(GL_CURRENT_TEXTURE_COORDS, tc);
    check(feq(tc[0], 0.5f) && feq(tc[1], 0.5f), "gluQuadricTexture");

    /* A lit sphere: full red where it faces the light, less towards the
       rim (n . L = 0.44 at x = 9). */
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const GLfloat black[4] = { 0, 0, 0, 1 }, red[4] = { 1, 0, 0, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, black);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, black);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, red);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, -20, 20);
    glMatrixMode(GL_MODELVIEW);
    clear();
    glEnable(GL_DEPTH_TEST);    /* the far side, unlit, is drawn last */
    gluSphere(q, 10, 32, 16);
    glDisable(GL_DEPTH_TEST);
    grab(ctx);
    int sphere = count_lit();
    check(sphere >= 290 && sphere <= 325 && chan(at(32, 32), 0) >= 245 && chan(at(41, 32), 0) < 160,
          "gluSphere, lit");
    glDisable(GL_LIGHTING);
    glDisable(GL_LIGHT0);
    const GLfloat dif[4] = { 0.8f, 0.8f, 0.8f, 1 }, amb[4] = { 0.2f, 0.2f, 0.2f, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, dif);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, amb);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);

    /* A cylinder of radius 5, height 10, turned to stand along +y: a
       10 x 10 square from the side. */
    clear();
    glPushMatrix();
    glRotatef(-90, 1, 0, 0);
    gluCylinder(q, 5, 5, 10, 32, 4);
    glPopMatrix();
    grab(ctx);
    int cyl = count_lit();
    check(cyl >= 95 && cyl <= 105 && at(32, 37) && !at(32, 30), "gluCylinder");

    /* In a display list, like any GL drawing. */
    GLuint l = glGenLists(1);
    glNewList(l, GL_COMPILE);
    gluDisk(q, 0, 10, 32, 1);
    glEndList();
    clear();
    glCallList(l);
    glDeleteLists(l, 1);
    grab(ctx);
    check(count_lit() == fill, "a quadric in a display list");

    gluCylinder(q, 1, 1, 1, 1, 1);
    check(quad_error == GLU_INVALID_VALUE, "a quadric with one slice: the error callback");
    gluDeleteQuadric(q);
    pixel_space();

    const char *ver = (const char *)gluGetString(GLU_VERSION);
    check(ver && !strncmp(ver, "1.3", 3) &&
          !strcmp((const char *)gluErrorString(GL_INVALID_ENUM), "invalid enumerant") &&
          !strcmp((const char *)gluErrorString(GLU_OUT_OF_MEMORY), "out of memory") &&
          gluCheckExtension((const GLubyte *)"GL_b", (const GLubyte *)"GL_a GL_b") &&
          !gluCheckExtension((const GLubyte *)"GL_", (const GLubyte *)"GL_a GL_b"),
          "gluGetString, gluErrorString, gluCheckExtension");
}

/* ---- post-processing (lglSetPost) ---------------------------------------- */

/* What the library's colour table should give: the same sums, done here. */
static int expect_lut(int i, float contrast, float brightness, float gamma)
{
    float v = i / 255.0f;
    v = (v - 0.5f) * contrast + 0.5f + brightness;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return (int)lrintf(powf(v, 1 / gamma) * 255);
}

static int near_chan(int got, int want, int tol)
{
    return abs(got - want) <= tol;
}

static int lut_ok(uint32_t plain, uint32_t got, float c, float b, float g)
{
    for (int k = 0; k < 3; k++)
        if (!near_chan(chan(got, k), expect_lut(chan(plain, k), c, b, g), 1))
            return 0;
    return 1;
}

static void test_post(LGLcontext *ctx)
{
    pixel_space();
    glClearColor(0.4f, 0.6f, 0.2f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0.9f, 0.1f, 0.5f);            /* a second colour, top right */
    glRecti(W / 2, H / 2, W, H);
    grab(ctx);
    uint32_t plain = at(4, 4), plain2 = at(W - 4, H - 4);
    static uint32_t before[W * H];
    memcpy(before, pix, sizeof pix);

    check(lglSetPost(ctx, "brightness:0.1") == 0 && (grab(ctx), 1) &&
          lut_ok(plain, at(4, 4), 1, 0.1f, 1) && lut_ok(plain2, at(W - 4, H - 4), 1, 0.1f, 1),
          "post: brightness 0.1");
    check(lglSetPost(ctx, "contrast:2") == 0 && (grab(ctx), 1) &&
          lut_ok(plain, at(4, 4), 2, 0, 1) && lut_ok(plain2, at(W - 4, H - 4), 2, 0, 1),
          "post: contrast 2 (around mid-grey, held to 0..255)");
    check(lglSetPost(ctx, "gamma:2.2") == 0 && (grab(ctx), 1) &&
          lut_ok(plain, at(4, 4), 1, 0, 2.2f) && lut_ok(plain2, at(W - 4, H - 4), 1, 0, 2.2f),
          "post: gamma 2.2");
    check(lglSetPost(ctx, "gamma:0.5, brightness:-0.2 ,contrast:1.5") == 0 && (grab(ctx), 1) &&
          lut_ok(plain, at(4, 4), 1.5f, -0.2f, 0.5f) && lut_ok(plain2, at(W - 4, H - 4), 1.5f, -0.2f, 0.5f),
          "post: contrast, brightness and gamma together, in that order");
    check(lglSetPost(ctx, "contrast:1,brightness:0,gamma:1") == 0 && (grab(ctx), 1) &&
          !memcmp(pix, before, sizeof pix), "post: the neutral table changes nothing");

    lglSetPost(ctx, "saturation:0");
    grab(ctx);
    int l = (77 * chan(plain, 0) + 150 * chan(plain, 1) + 29 * chan(plain, 2)) >> 8;
    uint32_t p = at(4, 4);
    check(chan(p, 0) == l && chan(p, 1) == l && chan(p, 2) == l, "post: saturation 0 is grey (luma)");
    lglSetPost(ctx, "saturation:2");
    grab(ctx);
    p = at(4, 4);
    int ok = 1;
    for (int k = 0; k < 3; k++) {
        int want = l + (chan(plain, k) - l) * 2;
        ok = ok && near_chan(chan(p, k), want < 0 ? 0 : want > 255 ? 255 : want, 1);
    }
    check(ok, "post: saturation 2 doubles the distance from grey");

    lglSetPost(ctx, "vignette:1");
    grab(ctx);
    float n = (0.5f / W) * 2 - 1, fcorner = 1 - (n * n + n * n) / 2;
    float m = ((W / 2 + 0.5f) / W) * 2 - 1, fmid = 1 - (m * m + m * m) / 2;
    ok = 1;
    for (int k = 0; k < 3; k++) {
        ok = ok && near_chan(chan(at(0, 0), k), (int)(chan(plain, k) * fcorner), 2);
        ok = ok && near_chan(chan(pix[(H / 2) * W + W / 2], k),
                             (int)(chan(before[(H / 2) * W + W / 2], k) * fmid), 2);
    }
    check(ok, "post: vignette 1, dark in the corner, as it was in the middle");

    lglSetPost(ctx, "scanlines:0.5");
    grab(ctx);
    ok = 1;                                 /* rows from the top: even kept, odd at half */
    for (int y = 0; y < 4; y++)
        for (int k = 0; k < 3; k++) {
            int was = chan(before[y * W + 4], k), got = chan(pix[y * W + 4], k);
            ok = ok && (y & 1 ? near_chan(got, was / 2, 1) : got == was);
        }
    check(ok, "post: scanlines 0.5, every other row from the top at half");

    lglSetPost(ctx, "dither:2");
    grab(ctx);
    ok = 1;
    int lit = 0;
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            uint32_t q = pix[(H - 1 - y) * W + x];
            for (int k = 0; k < 3; k++)
                ok = ok && (chan(q, k) == 0 || chan(q, k) == 255);
            lit += chan(q, 1) == 255;
        }
    int want = (int)lrintf(chan(plain, 1) / 255.0f * 16);
    check(ok && abs(lit - want) <= 1, "post: dither 2, only 0 and 255, in the right share over 4x4");

    check(lglSetPost(ctx, "gamma:2,saturation:0.5") == 0 && (grab(ctx), memcpy(before, pix, sizeof pix), 1) &&
          lglSetPost(ctx, "saturation:0.5,gamma:2") == 0 && (grab(ctx), 1) && !memcmp(pix, before, sizeof pix),
          "post: the order written does not matter");

    lglSetPost(ctx, "vignette");
    int refused = lglSetPost(ctx, "sepia") < 0 && lglSetPost(ctx, "contrast:9") < 0 &&
                  lglSetPost(ctx, "gamma:x") < 0 && lglSetPost(ctx, "brightness:") < 0 &&
                  lglSetPost(ctx, "dither:2.5") < 0;
    check(refused && !strcmp(lglGetPost(ctx), "vignette"),
          "post: bad chains refused, the one in force kept");
    glClear(GL_COLOR_BUFFER_BIT);
    glRecti(W / 2, H / 2, W, H);
    check(lglSetPost(ctx, "") == 0 && !strcmp(lglGetPost(ctx), "") && (grab(ctx), 1) &&
          at(4, 4) == plain && at(W - 4, H - 4) == plain2, "post: \"\" turns it off, the plain copy");
    GLubyte rb[4];
    lglSetPost(ctx, "saturation:0");
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    check(rb[0] == chan(plain, 0) && rb[2] == chan(plain, 2), "post: glReadPixels sees what GL drew");
    lglSetPost(ctx, NULL);
}

static const int blur_w[5] = {1, 4, 6, 4, 1};

/* blur:1 of one pixel of value v at offset (dx, dy) from it: across, then
   down, each pass rounded, as the library's two passes. */
static int expect_blur(int v, int dx, int dy)
{
    if (abs(dx) > 2 || abs(dy) > 2)
        return 0;
    int across = (blur_w[dx + 2] * v + 8) >> 4;
    return (blur_w[dy + 2] * across + 8) >> 4;
}

static void test_post_passes(LGLcontext *ctx)
{
    static uint32_t plain[W * H];
    pixel_space();

    /* blur: one green pixel */
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0, 1, 0);
    glBegin(GL_POINTS);
    glVertex2f(32.5f, 32.5f);
    glEnd();
    grab(ctx);
    int v = chan(at(32, 32), 1), ok = v == 255;
    lglSetPost(ctx, "blur");
    grab(ctx);
    for (int dy = -3; dy <= 3; dy++)
        for (int dx = -3; dx <= 3; dx++)
            ok = ok && chan(at(32 + dx, 32 + dy), 1) == expect_blur(v, dx, dy);
    check(ok, "post: blur, one pixel spread as [1 4 6 4 1] across and down");
    int one = chan(at(35, 32), 1);
    lglSetPost(ctx, "blur:2");
    grab(ctx);
    check(one == 0 && chan(at(35, 32), 1) > 0 && chan(at(38, 32), 1) == 0,
          "post: blur:2 reaches 3 pixels, blur:1 only 2");
    glClearColor(0.4f, 0.6f, 0.2f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    lglSetPost(ctx, NULL);
    grab(ctx);
    memcpy(plain, pix, sizeof pix);
    lglSetPost(ctx, "blur:3");
    grab(ctx);
    check(!memcmp(pix, plain, sizeof pix), "post: blur keeps a flat picture, edges too");

    /* pixelate: two colours, the edge off the 4-pixel grid */
    glClearColor(0.4f, 0.4f, 0.4f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0.6f, 0.6f, 0.6f);
    glRecti(W / 2 - 2, H / 2 + 1, W, H);
    lglSetPost(ctx, NULL);
    grab(ctx);
    memcpy(plain, pix, sizeof pix);
    lglSetPost(ctx, "pixelate:4");
    grab(ctx);
    ok = 1;
    for (int by = 0; by < H; by += 4)
        for (int bx = 0; bx < W; bx += 4)
            for (int k = 0; k < 3; k++)
            {
                int sum = 0;
                for (int y = by; y < by + 4; y++)
                    for (int x = bx; x < bx + 4; x++)
                        sum += chan(plain[y * W + x], k);
                int want = (sum + 8) / 16;
                for (int y = by; y < by + 4; y++)
                    for (int x = bx; x < bx + 4; x++)
                        ok = ok && chan(pix[y * W + x], k) == want;
            }
    check(ok, "post: pixelate:4, each 4x4 block its average");

    /* sharpen: the same picture; the edge overshoots on both sides */
    lglSetPost(ctx, "sharpen:1");
    grab(ctx);
    ok = 1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            uint32_t c = plain[y * W + x];
            int vv = chan(c, 1), sum = 0;
            int nx[4] = {x, x, x - 1, x + 1}, ny[4] = {y - 1, y + 1, y, y};
            for (int i = 0; i < 4; i++)
            {
                int xx = nx[i] < 0 ? 0 : nx[i] >= W ? W - 1 : nx[i];
                int yy = ny[i] < 0 ? 0 : ny[i] >= H ? H - 1 : ny[i];
                sum += chan(plain[yy * W + xx], 1);
            }
            int want = vv + ((256 * (4 * vv - sum)) >> 10);
            want = want < 0 ? 0 : want > 255 ? 255 : want;
            ok = ok && chan(pix[y * W + x], 1) == want;
        }
    int over = chan(at(W / 2 - 2, H - 4), 1) > chan(plain[3 * W + W / 2 - 2], 1) &&
               chan(at(W / 2 - 3, H - 4), 1) < chan(plain[3 * W + W / 2 - 3], 1);
    check(ok && over, "post: sharpen:1, c + (4c - 4 neighbours) / 4; brighter and darker at the edge");

    /* fxaa: a white triangle's shallow edge, stair-stepped without it */
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 1, 1);
    glBegin(GL_TRIANGLES);
    glVertex2f(0, 0);
    glVertex2f(W, 0);
    glVertex2f(W, 20);
    glEnd();
    lglSetPost(ctx, NULL);
    grab(ctx);
    memcpy(plain, pix, sizeof pix);
    int hard = 1;
    for (int i = 0; i < W * H; i++)
        hard = hard && ((pix[i] & 0xFF) == 0 || (pix[i] & 0xFF) == 255);
    lglSetPost(ctx, "fxaa");
    grab(ctx);
    int between = 0;
    for (int i = 0; i < W * H; i++)
        between += (pix[i] & 0xFF) > 0 && (pix[i] & 0xFF) < 255;
    check(hard && between > 10 && at(2, 60) == 0 && at(60, 2) == 0xFFFFFF,
          "post: fxaa softens a stair-stepped edge, leaves the rest");
    glClearColor(0.4f, 0.6f, 0.2f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    lglSetPost(ctx, NULL);
    grab(ctx);
    memcpy(plain, pix, sizeof pix);
    lglSetPost(ctx, "fxaa");
    grab(ctx);
    check(!memcmp(pix, plain, sizeof pix), "post: fxaa leaves a flat picture alone");

    /* bloom: a white square on grey below the threshold */
    glClearColor(0.4f, 0.4f, 0.4f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(1, 1, 1);
    glRecti(28, 28, 36, 36);
    lglSetPost(ctx, NULL);
    grab(ctx);
    uint32_t grey = at(1, 1);
    lglSetPost(ctx, "bloom:1");
    grab(ctx);
    check(at(1, 1) == grey && at(62, 62) == grey && chan(at(26, 32), 1) > chan(grey, 1) &&
              at(32, 32) == 0xFFFFFF,
          "post: bloom:1 spills light round a bright square, nowhere else");

    lglSetPost(ctx, "pixelate:4,saturation:0");
    grab(ctx);
    uint32_t q = at(29, 29);
    check(chan(q, 0) == chan(q, 1) && chan(q, 1) == chan(q, 2) && at(28, 28) == at(31, 31),
          "post: a pass effect and a pixel one together");

    lglSetPost(ctx, "blur");
    check(lglSetPost(ctx, "blur:9") < 0 && lglSetPost(ctx, "blur:0") < 0 &&
              lglSetPost(ctx, "pixelate:1") < 0 && lglSetPost(ctx, "bloom:3") < 0 &&
              lglSetPost(ctx, "fxaa:1") < 0 && lglSetPost(ctx, "sharpen:-1") < 0 &&
              !strcmp(lglGetPost(ctx), "blur"),
          "post: bad pass-effect values refused");
    lglSetPost(ctx, NULL);

    /* an odd size, then resized: the buffers follow */
    LGLcontext *odd = lglCreateContext(37, 23, 0);
    static uint32_t big[50 * 31];
    ok = odd && lglMakeCurrent(odd) == 0;
    if (ok)
    {
        glClearColor(0.2f, 0.4f, 0.6f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        lglCopyToXRGB(odd, big, 50, 50, 31);
        uint32_t flat = big[0];
        lglSetPost(odd, "fxaa,sharpen,blur:2,bloom,pixelate:5,vignette:0");
        lglCopyToXRGB(odd, big, 50, 50, 31);
        ok = big[0] == flat && big[22 * 50 + 36] == flat;
        ok = ok && lglResizeBuffers(odd, 50, 31) == 0;
        glViewport(0, 0, 50, 31);
        glClear(GL_COLOR_BUFFER_BIT);
        lglCopyToXRGB(odd, big, 50, 50, 31);
        ok = ok && big[0] == flat && big[30 * 50 + 49] == flat;
        lglMakeCurrent(ctx);
        lglDestroyContext(odd);
    }
    check(ok, "post: an odd-sized context, resized: a flat picture stays flat");
}

/* A quad filling the view at eye distance `dist` (perspective 60 deg,
   square), colour r, g, b. */
static void wall(float dist, float r, float g, float b)
{
    float s = dist * 0.6f;                  /* > tan(30 deg) * dist */
    glColor3f(r, g, b);
    glBegin(GL_QUADS);
    glVertex3f(-s, -s, -dist);
    glVertex3f(s, -s, -dist);
    glVertex3f(s, s, -dist);
    glVertex3f(-s, s, -dist);
    glEnd();
}

/* Vertical stripes one pixel wide, white and black, over columns x0..x1
   of the picture at eye distance `dist` (drawn as lines in window
   coordinates, mapped back through the perspective). */
static void stripes(float dist, int x0, int x1)
{
    float half = dist * tanf(30 * 3.14159265f / 180);
    glBegin(GL_QUADS);
    for (int x = x0; x < x1; x++)
    {
        float k = (x & 1) ? 1.0f : 0.0f;
        float l = (x / (float)W * 2 - 1) * half, r = ((x + 1) / (float)W * 2 - 1) * half;
        glColor3f(k, k, k);
        glVertex3f(l, -half, -dist);
        glVertex3f(r, -half, -dist);
        glVertex3f(r, half, -dist);
        glVertex3f(l, half, -dist);
    }
    glEnd();
}

static int fog_ok(uint32_t got, uint32_t was, const float fogc[3], float density, float d)
{
    float f = 1 - expf(-density * d);
    for (int k = 0; k < 3; k++)
    {
        float want = chan(was, k) + (fogc[k] * 255 - chan(was, k)) * f;
        if (fabsf(chan(got, k) - want) > 2)
            return 0;
    }
    return 1;
}

static uint32_t cb_seen_center;
static float cb_seen_depth;
static int cb_calls;

static void invert_cb(uint32_t *px, const float *depth, int w, int h, void *user)
{
    (void)user;
    cb_calls++;
    cb_seen_center = px[(h / 2) * w + w / 2];
    cb_seen_depth = depth ? depth[(h / 2) * w + w / 2] : -1;
    for (int i = 0; i < w * h; i++)
        px[i] = ~px[i] & 0xFFFFFF;
}

static void test_post_depth(LGLcontext *ctx)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60, 1, 1, 11);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    wall(6, 1, 0, 0);                       /* distance (6 - 1) / 10 = 0.5 */
    lglSetPost(ctx, NULL);
    grab(ctx);
    uint32_t red = at(32, 32);
    const float blue[3] = {0, 0, 1}, grey[3] = {128 / 255.0f, 128 / 255.0f, 128 / 255.0f};
    lglSetPost(ctx, "fog:2");
    grab(ctx);
    check(fog_ok(at(32, 32), red, blue, 2, 0.5f), "post: fog:2 at distance 0.5, the clear colour's");
    lglSetPost(ctx, "fog:1:808080");
    grab(ctx);
    check(fog_ok(at(32, 32), red, grey, 1, 0.5f), "post: fog:1 with its own colour (hex)");

    /* lglSetPostDepth: the same window depth read with planes 1 and 21 */
    float n = 1, f = 11, zn = (f + n) / (f - n) - 2 * f * n / ((f - n) * 6);
    float d2 = (2 * 21 * 1 / (22 - zn * 20) - 1) / 20;
    lglSetPostDepth(ctx, 1, 21);
    lglSetPost(ctx, "fog:2");
    grab(ctx);
    int given = fog_ok(at(32, 32), red, blue, 2, d2);
    lglSetPostDepth(ctx, 0, 0);
    check(given, "post: lglSetPostDepth's planes used for the distance");

    /* orthographic: the depth as it is (z 0 -> window depth 0.5) */
    pixel_space();
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glColor3f(1, 0, 0);
    glRecti(0, 0, W, H);
    grab(ctx);
    check(fog_ok(at(32, 32), red, blue, 2, 0.5f), "post: under glOrtho, the window depth as it is");
    glDisable(GL_DEPTH_TEST);

    LGLcontext *flat = lglCreateContext(8, 8, 0);
    check(flat && lglSetPost(flat, "fog") < 0 && lglSetPost(flat, "dof") < 0 &&
              lglSetPost(flat, "fog:0") < 0 && lglSetPost(ctx, "fog:2:12345") < 0 &&
              lglSetPost(ctx, "dof:2") < 0 && lglSetPost(ctx, "dof:0.5:0") < 0,
          "post: fog and dof refused without a depth buffer, bad values refused");
    lglDestroyContext(flat);

    /* depth of field: stripes at the focus (0.5), at focus + range (0.7),
       and far behind (1.0: the background, nothing drawn) */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60, 1, 1, 11);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);
    glClearColor(0.5f, 0.5f, 0.5f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    stripes(6, 0, 24);                      /* distance 0.5 */
    stripes(8, 40, W);                      /* distance 0.7 */
    lglSetPost(ctx, NULL);
    grab(ctx);
    static uint32_t sharp[W * H], blurred[W * H];
    memcpy(sharp, pix, sizeof pix);
    lglSetPost(ctx, "blur:2");
    grab(ctx);
    memcpy(blurred, pix, sizeof pix);
    lglSetPost(ctx, "dof:0.5:0.2");
    grab(ctx);
    int ok = 1;
    for (int x = 4; x < 20; x++)
        ok = ok && pix[32 * W + x] == sharp[32 * W + x];
    check(ok, "post: dof, stripes at the focus kept as they are");
    ok = 1;
    for (int x = 46; x < 60; x++)
    {
        int want = (chan(sharp[32 * W + x], 1) + chan(blurred[32 * W + x], 1)) / 2;
        ok = ok && abs(chan(pix[32 * W + x], 1) - want) <= 2;
    }
    check(ok && sharp[32 * W + 50] != blurred[32 * W + 50],
          "post: dof, stripes at focus + range halfway between sharp and blurred");
    /* the same stripes put at the far plane's side: all blurred */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    stripes(10.5f, 0, W);                   /* distance 0.95 */
    lglSetPost(ctx, NULL);
    grab(ctx);
    memcpy(sharp, pix, sizeof pix);
    lglSetPost(ctx, "blur:2");
    grab(ctx);
    memcpy(blurred, pix, sizeof pix);
    lglSetPost(ctx, "dof:0.5:0.2");
    grab(ctx);
    check(!memcmp(pix, blurred, sizeof pix) && memcmp(pix, sharp, sizeof pix),
          "post: dof, stripes far behind the focus fully blurred");
    glDisable(GL_DEPTH_TEST);

    /* the program's own effect */
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    wall(6, 1, 0, 0);
    glDisable(GL_DEPTH_TEST);
    lglSetPost(ctx, NULL);
    grab(ctx);
    uint32_t before = at(32, 32);
    lglSetPostCallback(ctx, invert_cb, NULL);
    cb_calls = 0;
    grab(ctx);
    check(cb_calls == 1 && cb_seen_center == before && fabsf(cb_seen_depth - 0.5f) < 0.01f &&
              at(32, 32) == (~before & 0xFFFFFF),
          "post: lglSetPostCallback gets the picture and the distances, changes it");
    lglSetPost(ctx, "saturation:0");
    grab(ctx);
    uint32_t inv = ~before & 0xFFFFFF;
    int l = (77 * chan(inv, 0) + 150 * chan(inv, 1) + 29 * chan(inv, 2)) >> 8;
    check(chan(at(32, 32), 0) == l && chan(at(32, 32), 2) == l,
          "post: the callback runs before the per-pixel effects");
    lglSetPostCallback(ctx, NULL, NULL);
    lglSetPost(ctx, NULL);
    grab(ctx);
    check(at(32, 32) == before, "post: the callback removed, the plain copy again");

    /* lglPostEffects: what it lists is what lglSetPost takes */
    int neff, eff_ok = 1;
    const LGLposteffect *eff = lglPostEffects(&neff);
    LGLcontext *noz = lglCreateContext(8, 8, 0); /* no depth: fog and dof refused */
    for (int i = 0; i < neff; i++) {
        char spec[64];
        LGLcontext *ec = eff[i].needs_depth ? ctx : noz;
        if (eff[i].value) {
            snprintf(spec, sizeof spec, "%s:%g", eff[i].name, eff[i].def);
            eff_ok &= lglSetPost(ec, spec) == 0;            /* its default, written out */
            snprintf(spec, sizeof spec, "%s:%g", eff[i].name, eff[i].max + 1);
            eff_ok &= lglSetPost(ec, spec) < 0;             /* past its range */
            snprintf(spec, sizeof spec, "%s:%g", eff[i].name, eff[i].min - 1);
            eff_ok &= lglSetPost(ec, spec) < 0;
            if (eff[i].whole) {
                snprintf(spec, sizeof spec, "%s:%g", eff[i].name, eff[i].min + 0.5f);
                eff_ok &= lglSetPost(ec, spec) < 0;         /* not whole */
            }
        } else {
            snprintf(spec, sizeof spec, "%s:1", eff[i].name);
            eff_ok &= lglSetPost(ec, spec) < 0;             /* takes no value */
        }
        eff_ok &= lglSetPost(ec, eff[i].name) == 0;         /* its name alone */
        eff_ok &= !eff[i].needs_depth || lglSetPost(noz, eff[i].name) < 0;
    }
    lglSetPost(ctx, NULL);
    lglDestroyContext(noz);
    check(neff == 14 && eff_ok, "post: lglPostEffects lists the 14 effects with the ranges lglSetPost takes");

    /* LEPTOS_GL_POST: every new context's chain */
    setenv("LEPTOS_GL_POST", "saturation:0,vignette", 1);
    LGLcontext *envc = lglCreateContext(8, 8, 0);
    setenv("LEPTOS_GL_POST", "fog", 1); /* not taken: no depth buffer (said once on stderr) */
    LGLcontext *envd = lglCreateContext(8, 8, 0);
    unsetenv("LEPTOS_GL_POST");
    LGLcontext *envn = lglCreateContext(8, 8, 0);
    check(envc && envd && envn && !strcmp(lglGetPost(envc), "saturation:0,vignette") &&
              !strcmp(lglGetPost(envd), "") && !strcmp(lglGetPost(envn), ""),
          "post: LEPTOS_GL_POST is a new context's chain (one not taken is left out)");
    lglDestroyContext(envc);
    lglDestroyContext(envd);
    lglDestroyContext(envn);
}

/* ---- the extensions games ask for --------------------------------------- */

/* ---- what ported games ran into ---------------------------------------- */

static void test_ported(LGLcontext *ctx)
{
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glDisable(GL_LIGHTING);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    pixel_space();

    /* A colour above 1 is 1, before the texture takes its part. */
    GLuint tex;
    glGenTextures(1, &tex);
    solid_texture(tex, 128, 64, 0, 255);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    clear();
    glColor3f(1.6f, 1.6f, 1.6f);
    solid(4, 4, 40, 40);
    grab(ctx);
    check(near_int(at(20, 20), 128, 64, 0), "glColor3f(1.6, ...) over a texture: as 1.0");

    /* GL_ADD without GL_COMBINE (GL_EXT_texture_env_add). */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
    GLint mode = 0;
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &mode);
    clear();
    glColor3f(0.25f, 0.875f, 0.5f);
    solid(4, 4, 40, 40);
    grab(ctx);
    check(mode == GL_ADD && glGetError() == GL_NO_ERROR && near_int(at(20, 20), 192, 255, 128),
          "GL_TEXTURE_ENV_MODE GL_ADD: the sum, held to 1");
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glDisable(GL_TEXTURE_2D);
    glDeleteTextures(1, &tex);

    /* Small triangles far from the window's origin: culling takes none that
       faces us, and a wall of them has no holes. */
    glViewport(-1800, -900, 1920, 1080);        /* the buffer is its top right corner */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 1920, 0, 1080, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_CULL_FACE);
    clear();
    glColor3f(1, 1, 1);
    glBegin(GL_TRIANGLES);
    const float step = 0.37f, ox = 1804.03f, oy = 904.07f;
    for (int j = 0; j < 80; j++)
        for (int i = 0; i < 80; i++) {
            float x = ox + (float)i * step, y = oy + (float)j * step;
            float x1 = ox + (float)(i + 1) * step, y1 = oy + (float)(j + 1) * step;
            glVertex2f(x, y); glVertex2f(x1, y); glVertex2f(x1, y1);
            glVertex2f(x, y); glVertex2f(x1, y1); glVertex2f(x, y1);
        }
    glEnd();
    grab(ctx);
    int holes = 0;
    for (int y = 6; y < 32; y++)
        for (int x = 6; x < 32; x++)
            holes += (at(x, y) & 0xFFFFFF) == 0;
    check(holes == 0, "a wall of triangles smaller than a pixel: no holes");
    if (holes)
        printf("gltest:   (%d holes)\n", holes);
    glDisable(GL_CULL_FACE);
    glViewport(0, 0, W, H);
    pixel_space();

    /* A line to a point that is no number: nothing, and at once. */
    clear();
    glBegin(GL_LINES);
    glVertex2f(10, 10);
    glVertex2f(NAN, 20);
    glVertex2f(5, 30);
    glVertex2f(25, 30);
    glEnd();
    grab(ctx);
    int lit = count_lit();
    check(lit >= 19 && lit <= 21, "a line to NaN draws nothing, the next one is there");

    /* The material follows the colour, whatever glMaterial says meanwhile, and
       when glPopAttrib brings a colour back. */
    GLfloat got[4], white[4] = { 1, 1, 1, 1 };
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    glEnable(GL_COLOR_MATERIAL);
    glColor3f(1, 0, 0);
    glMaterialfv(GL_FRONT, GL_DIFFUSE, white);
    glGetMaterialfv(GL_FRONT, GL_DIFFUSE, got);
    check(got[0] == 1 && got[1] == 0 && got[2] == 0, "glMaterial does not change what GL_COLOR_MATERIAL tracks");
    glPushAttrib(GL_CURRENT_BIT);
    glColor3f(1, 1, 1);
    glPopAttrib();
    glGetMaterialfv(GL_BACK, GL_AMBIENT, got);
    check(got[0] == 1 && got[1] == 0 && got[2] == 0, "glPopAttrib(GL_CURRENT_BIT): the material too");
    glDisable(GL_COLOR_MATERIAL);
    glMaterialfv(GL_FRONT, GL_DIFFUSE, white);
    glGetMaterialfv(GL_FRONT, GL_DIFFUSE, got);
    check(got[1] == 1, "... and without tracking glMaterial counts again");
    glPopAttrib();
}

extern void *own_variable(void);                /* ownvar.c */

static void test_game_extensions(LGLcontext *ctx)
{
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    const char *names[] = { "GL_EXT_texture_env_add", "GL_ARB_point_parameters",
                            "GL_EXT_point_parameters", "GL_EXT_compiled_vertex_array",
                            "GL_SGIS_generate_mipmap", "GL_SGIS_texture_edge_clamp",
                            "GL_EXT_texture_edge_clamp", "GL_EXT_bgra" };
    int all = ext != NULL;
    for (unsigned i = 0; all && i < sizeof names / sizeof names[0]; i++)
        if (!strstr(ext, names[i])) {
            printf("gltest:   (%s missing)\n", names[i]);
            all = 0;
        }
    check(all, "GL_EXTENSIONS names env_add, point_parameters (ARB, EXT), compiled_vertex_array, generate_mipmap, edge_clamp, bgra");

    /* compiled vertex arrays: found by name, a lock and unlock around a draw */
    PFNGLLOCKARRAYSEXTPROC lock = (PFNGLLOCKARRAYSEXTPROC)lglGetProcAddress("glLockArraysEXT");
    PFNGLUNLOCKARRAYSEXTPROC unlock = (PFNGLUNLOCKARRAYSEXTPROC)lglGetProcAddress("glUnlockArraysEXT");
    PFNGLPOINTPARAMETERFVARBPROC ppfv =
        (PFNGLPOINTPARAMETERFVARBPROC)lglGetProcAddress("glPointParameterfvARB");
    PFNGLPOINTPARAMETERFEXTPROC ppf_ext =
        (PFNGLPOINTPARAMETERFEXTPROC)lglGetProcAddress("glPointParameterfEXT");
    check(lock && unlock && ppfv && ppf_ext && lglGetProcAddress("glPointParameterf"),
          "glLockArraysEXT, glUnlockArraysEXT, glPointParameter(f, fv)(ARB, EXT, plain) by name");
    check((void *)ppf_ext != own_variable(), "a name that is also a variable of the program: the function");
    if (!lock || !unlock || !ppfv || !ppf_ext)
        return;
    clear();
    pixel_space();
    static const GLfloat tri[] = { 4, 4, 60, 4, 32, 60 };
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, tri);
    glColor3f(1, 1, 1);
    lock(0, 3);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    unlock();
    glDisableClientState(GL_VERTEX_ARRAY);
    lock(0, 0);
    int bad = glGetError() == GL_INVALID_VALUE;
    grab(ctx);
    check(near_color(at(32, 20), 1, 1, 1, 0) && bad, "locked arrays draw; a lock of 0 is GL_INVALID_VALUE");

    /* point parameters: size / distance (attenuation 0, 0, 1) */
    GLfloat att[3] = { 0, 0, 1 };
    ppfv(GL_POINT_DISTANCE_ATTENUATION_ARB, att);
    GLfloat back[3] = { -1, -1, -1 };
    glGetFloatv(GL_POINT_DISTANCE_ATTENUATION_ARB, back);
    check(back[0] == 0 && back[1] == 0 && back[2] == 1, "the attenuation reads back");
    glPointSize(8);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-1, 1, -1, 1, 0.5, 10);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    int lit[2];
    const float dist[2] = { 1, 2 };
    for (int i = 0; i < 2; i++) {
        clear();
        glBegin(GL_POINTS);
        glVertex3f(0, 0, -dist[i]);
        glEnd();
        grab(ctx);
        lit[i] = count_lit();
    }
    check(lit[0] == 64 && lit[1] == 16, "size 8 at distance 1 is 8x8, at distance 2 is 4x4");
    printf("gltest:   (%d and %d pixels)\n", lit[0], lit[1]);
    ppf_ext(GL_POINT_SIZE_MIN_EXT, 6);
    clear();
    glBegin(GL_POINTS);
    glVertex3f(0, 0, -2);
    glEnd();
    grab(ctx);
    check(count_lit() == 36, "GL_POINT_SIZE_MIN 6: the far point is 6x6");
    glPushAttrib(GL_POINT_BIT);
    ppf_ext(GL_POINT_SIZE_MIN_EXT, 0);
    glPopAttrib();
    GLfloat mn = 0;
    glGetFloatv(GL_POINT_SIZE_MIN_ARB, &mn);
    check(mn == 6, "glPopAttrib(GL_POINT_BIT) brings the minimum back");
    ppf_ext(GL_POINT_SIZE_MIN_EXT, -1);
    int e1 = glGetError() == GL_INVALID_VALUE;
    ppf_ext(GL_POINT_DISTANCE_ATTENUATION_ARB, 1);
    int e2 = glGetError() == GL_INVALID_ENUM;
    check(e1 && e2, "a negative size, and the attenuation given one number, are refused");
    att[0] = 1; att[2] = 0;
    ppfv(GL_POINT_DISTANCE_ATTENUATION_ARB, att);
    ppf_ext(GL_POINT_SIZE_MIN_EXT, 0);
    glPointSize(1);

    /* generated mipmaps: a 4x4 of red and blue columns averages to purple */
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP_SGIS, GL_TRUE);
    GLint gen = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_GENERATE_MIPMAP_SGIS, &gen);
    GLubyte img[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        int red = (i % 4) % 2 == 0;
        img[i * 4 + 0] = red ? 255 : 0;
        img[i * 4 + 1] = 0;
        img[i * 4 + 2] = red ? 0 : 255;
        img[i * 4 + 3] = 255;
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    GLint w1 = 0, w2 = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 1, GL_TEXTURE_WIDTH, &w1);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 2, GL_TEXTURE_WIDTH, &w2);
    GLubyte one[4] = { 0 };
    glGetTexImage(GL_TEXTURE_2D, 2, GL_RGBA, GL_UNSIGNED_BYTE, one);
    check(gen == GL_TRUE && w1 == 2 && w2 == 1 && one[0] >= 127 && one[0] <= 128 &&
          one[2] >= 127 && one[2] <= 128, "GL_GENERATE_MIPMAP_SGIS: levels 2x2 and 1x1, purple");
    /* a sub-image into level 0: the 1x1 follows */
    GLubyte green[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        green[i * 4 + 0] = 0; green[i * 4 + 1] = 255; green[i * 4 + 2] = 0; green[i * 4 + 3] = 255;
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, green);
    glGetTexImage(GL_TEXTURE_2D, 2, GL_RGBA, GL_UNSIGNED_BYTE, one);
    check(one[0] == 0 && one[1] == 255 && one[2] == 0, "a new level 0 (glTexSubImage2D) makes the levels again");
    /* complete with a mipmap filter: a minified quad samples it */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    clear();
    pixel_space();
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(0, 0);
    glTexCoord2f(1, 0); glVertex2f(2, 0);
    glTexCoord2f(1, 1); glVertex2f(2, 2);
    glTexCoord2f(0, 1); glVertex2f(0, 2);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    grab(ctx);
    check(near_color(at(0, 0), 0, 1, 0, 2), "the texture is complete with a mipmap filter");
    glDeleteTextures(1, &t);
    check(glGetError() == GL_NO_ERROR, "game extensions: no stray errors");
}

/* ---- threads (bands.c) ------------------------------------------------- */

#define BW 200
#define BH 150                      /* not a whole number of 16-row stripes */

static GLUquadric *band_quad;
static GLuint band_tex;

/* Everything at once: lit, textured spheres, depth, stencil, blending,
   polygon offset, a polygon stipple, a scissor box, and lines and points
   drawn over triangles queued before them. */
static void band_scene(void)
{
    glClearColor(0.1f, 0.1f, 0.2f, 1);
    glClearDepth(1.0);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(50, (double)BW / BH, 1, 30);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, 0, -5);

    /* stencil: 1 where the first sphere is */
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, band_tex);
    gluQuadricTexture(band_quad, GL_TRUE);
    glPushMatrix();
    glTranslatef(-0.8f, 0.2f, 0);
    gluSphere(band_quad, 1.1, 40, 28);
    glPopMatrix();
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);

    /* a blended quad, only where the stencil is not 1 */
    glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBegin(GL_QUADS);
    glColor4f(1, 0.5f, 0, 0.6f); glVertex3f(-2, -1.5f, 0.3f);
    glColor4f(0, 1, 0.5f, 0.6f); glVertex3f(2.2f, -1.5f, -0.5f);
    glColor4f(0.5f, 0, 1, 0.6f); glVertex3f(2.2f, 1.6f, -0.5f);
    glColor4f(1, 1, 1, 0.6f);    glVertex3f(-2, 1.6f, 0.3f);
    glEnd();
    glDisable(GL_BLEND);
    glDisable(GL_STENCIL_TEST);

    /* polygon offset and a stipple, inside a scissor box */
    static GLubyte stipple[128];
    for (int i = 0; i < 128; i++)
        stipple[i] = (i / 4) & 1 ? 0xAA : 0x55;
    glPolygonStipple(stipple);
    glEnable(GL_POLYGON_STIPPLE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1, -1);
    glEnable(GL_SCISSOR_TEST);
    glScissor(20, 13, 150, 101);
    glColor3f(1, 1, 0);
    glPushMatrix();
    glTranslatef(0.9f, -0.3f, 0.2f);
    gluSphere(band_quad, 0.9, 24, 16);
    glPopMatrix();
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_POLYGON_STIPPLE);

    /* lines and points after triangles: they must land on top */
    glDisable(GL_DEPTH_TEST);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0);
    glVertex3f(-2, -1.8f, 1); glVertex3f(2, -1.8f, 1); glVertex3f(0, 1.8f, 1);
    glEnd();
    glBegin(GL_LINES);
    glColor3f(0, 1, 0);
    glVertex3f(-2, 0, 1); glVertex3f(2, 0.1f, 1);
    glEnd();
    glPointSize(3);
    glBegin(GL_POINTS);
    glColor3f(0, 0, 1);
    glVertex3f(0, -1, 1);
    glEnd();
    glPointSize(1);
}

static void band_read(LGLcontext *bctx, uint32_t *color, float *depth, uint8_t *stencil)
{
    lglCopyToXRGB(bctx, color, BW, BW, BH);
    glReadPixels(0, 0, BW, BH, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
    glReadPixels(0, 0, BW, BH, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, stencil);
}

static void test_bands(LGLcontext *ctx)
{
    int start = lglGetThreads();
    check(start >= 1 && start <= 8, "lglGetThreads: 1 to 8 threads");
    check(lglSetThreads(4) == 4 && lglGetThreads() == 4, "lglSetThreads(4): 4 threads");
    check(lglSetThreads(99) == 8, "lglSetThreads(99): at most 8");
    check(lglSetThreads(0) == start, "lglSetThreads(0): back to the start");

    LGLcontext *bctx = lglCreateContext(BW, BH, LGL_DEPTH | LGL_STENCIL);
    static uint32_t c1[BW * BH], cn[BW * BH];
    static float d1[BW * BH], dn[BW * BH];
    static uint8_t s1[BW * BH], sn[BW * BH];
    band_quad = gluNewQuadric();
    if (!bctx || !band_quad || lglMakeCurrent(bctx) < 0) {
        check(0, "bands: a second context");
        lglMakeCurrent(ctx);
        return;
    }
    static uint32_t checker[16 * 16];
    for (int i = 0; i < 16 * 16; i++)
        checker[i] = ((i / 16 / 4 + i % 16 / 4) & 1) ? 0xFFFFFFFF : 0xFF3060C0;
    glGenTextures(1, &band_tex);
    glBindTexture(GL_TEXTURE_2D, band_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, checker);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    lglSetThreads(1);
    band_scene();
    band_read(bctx, c1, d1, s1);
    int lit = 0;
    for (int i = 0; i < BW * BH; i++)
        if ((c1[i] & 0xFFFFFF) != (c1[0] & 0xFFFFFF))
            lit++;
    check(lit > BW * BH / 3, "bands: the scene draws on one thread");

    int same[3] = { 1, 1, 1 };
    const int counts[] = { 2, 3, 4, 7 };
    for (unsigned k = 0; k < sizeof counts / sizeof counts[0]; k++) {
        lglSetThreads(counts[k]);
        band_scene();
        band_read(bctx, cn, dn, sn);
        if (memcmp(c1, cn, sizeof c1)) same[0] = 0;
        if (memcmp(d1, dn, sizeof d1)) same[1] = 0;
        if (memcmp(s1, sn, sizeof s1)) same[2] = 0;
    }
    check(same[0], "bands: 2, 3, 4 and 7 threads draw the same colours as one, bit for bit");
    check(same[1], "bands: ... the same depths");
    check(same[2], "bands: ... the same stencil");

    /* Lines after queued triangles: on top (the red triangle, the green
       line across it, the blue point), on 4 threads. */
    lglSetThreads(4);
    band_scene();
    band_read(bctx, cn, dn, sn);
    int green = 0, blue = 0;
    for (int i = 0; i < BW * BH; i++) {
        if ((cn[i] & 0xFFFFFF) == 0x00FF00) green++;
        if ((cn[i] & 0xFFFFFF) == 0x0000FF) blue++;
    }
    check(green > BW / 2 && blue >= 4, "bands: a line and a point drawn after triangles are on top");

    /* glReadPixels straight after glEnd sees the triangle. */
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glColor3f(1, 1, 1);
    glBegin(GL_QUADS);
    glVertex2f(-1, -1); glVertex2f(1, -1); glVertex2f(1, 1); glVertex2f(-1, 1);
    glEnd();
    GLubyte px[4] = { 0 };
    glReadPixels(BW / 2, BH - 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    check(px[0] == 255 && px[1] == 255 && px[2] == 255, "bands: glReadPixels right after glEnd sees the quad");

    lglSetThreads(0);
    glDeleteTextures(1, &band_tex);
    gluDeleteQuadric(band_quad);
    lglMakeCurrent(ctx);
    lglDestroyContext(bctx);
    check(glGetError() == GL_NO_ERROR, "bands: back on the first context, no errors");
}

int main(void)
{
    LGLcontext *ctx = lglCreateContext(W, H, LGL_DEPTH | LGL_STENCIL);
    if (!ctx || lglMakeCurrent(ctx) < 0) {
        printf("gltest: FAIL could not make a context\n");
        return 1;
    }
    test_errors();
    test_matrices();
    test_coverage(ctx);
    test_depth(ctx);
    test_shading(ctx);
    test_perspective(ctx);
    test_cull_modes(ctx);
    test_lines_points(ctx);
    test_arrays(ctx);
    test_textures(ctx);
    test_multitexture(ctx);
    test_combine(ctx);
    test_fragments(ctx);
    test_pixels(ctx);
    test_lighting(ctx);
    test_lists(ctx);
    test_attrib();
    test_select(ctx);
    test_eval(ctx);
    test_glu(ctx);
    test_post(ctx);
    test_post_passes(ctx);
    test_post_depth(ctx);
    test_ported(ctx);
    test_game_extensions(ctx);
    test_bands(ctx);
    check(glGetError() == GL_NO_ERROR, "no stray errors");

    lglMakeCurrent(NULL);
    lglDestroyContext(ctx);
    printf("gltest: %s (%d failures)\n", failures ? "FAIL" : "all passed", failures);
    return failures ? 1 : 0;
}
