/*
 * Post-processing (<GL/lept.h>: lglSetPost, lglGetPost): effects on the
 * finished picture as it leaves the context. lglCopyToXRGB (and so
 * lglSwapWindow, and SDL's GL driver) copies through here when a chain is
 * set; GL's own buffers are never changed, so glReadPixels still sees what
 * GL drew.
 *
 * A chain is written "name[:value],name[:value],...". The effects run in a
 * fixed order, whatever the order written. First those that look at a
 * pixel's neighbours, each a pass over a copy of the picture:
 *
 *   fog:d[:RRGGBB] 0..10 (2)   fog by distance (0 near, 1 far: see
 *                              lglSetPostDepth): mixed with the fog's
 *                              colour by 1 - e^(-d * distance); the colour
 *                              is glClearColor's unless given (hex)
 *   (fxaa, sharpen: below)
 *   dof:f[:r]      0..1 (0.25, 0.2)  depth of field: sharp at distance f,
 *                              blurred away from it (dof_amount: sharp
 *                              within r/2, fully blurred from 1.5 r)
 *   fxaa           -           edge antialiasing, FXAA-style: a pixel on
 *                              an edge (its luma differs from its
 *                              neighbours') is blended towards the
 *                              neighbour across the edge, the more the
 *                              less it fits in (no search along the edge
 *                              for its ends, as full FXAA has)
 *   sharpen:a      0..2 (0.5)  c + a * (4c - up - down - left - right) / 4
 *                              (the order: fog, fxaa, sharpen, dof, blur,
 *                              bloom, pixelate; then the program's own,
 *                              lglSetPostCallback)
 *   blur:n         1..8 (1)    n passes of a 5-tap blur, [1 4 6 4 1] / 16,
 *                              across then down (blur_line)
 *   bloom:s        0..2 (0.6)  light spilling round bright parts: what is
 *                              above 60% in a quarter-size copy, blurred
 *                              twice, scaled up and added, times s
 *   pixelate:n     2..64 (4)   n x n blocks of their average colour
 *
 * then those done pixel by pixel, in the pass that copies the picture out:
 *
 *   saturation:s   0..4 (1)    each channel mixed with the pixel's luma:
 *                              Y + (c - Y) * s; 0 is grey
 *   contrast:c     0..4 (1)    \
 *   brightness:b   -1..1 (0)    } one table per channel value, build_lut
 *   gamma:g        0.2..5 (1)  /
 *   vignette:v     0..1 (0.3)  darker towards the corners: times
 *                              1 - v * (nx^2 + ny^2) / 2, nx and ny the
 *                              pixel's place from the centre, -1..1
 *   scanlines:v    0..1 (0.3)  every other row (the 2nd, 4th, ... from
 *                              the top) times 1 - v
 *   dither:n       2..64 (4)   n levels a channel, with a 4x4 ordered
 *                              (Bayer) dither
 *
 * The pixel-by-pixel ones are done in the one pass the copy makes anyway
 * (it turns the rows over and drops alpha): tables built when the chain is
 * set, and a few integer operations a pixel. A chain with any of the
 * others first copies the picture into a buffer of its own (top row first,
 * alpha dropped), works on that, then copies out from there.
 */
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

#define SPEC_MAX 256

struct gl_post
{
    char spec[SPEC_MAX];
    float brightness, contrast, gamma, saturation, vignette, scanlines;
    int dither;
    int sat, lut_on, vig, scan; /* which of them are in force */
    int sat256;                 /* saturation, times 256 */
    int scan256;                /* a dark row's factor, times 256 */
    uint8_t lut[256];
    uint8_t dtab[16][256]; /* dither: Bayer cell, value -> output */
    int vig_w, vig_h;      /* the size fx and fy were made for */
    uint16_t *fx, *fy;     /* vignette: what each column, row takes off (of 256) */

    /* The pass effects. */
    int fxaa, blur, pixelate; /* on; passes; block size (0: off) */
    float sharpen, bloom;     /* 0: off */
    int passes;               /* any of them on */
    int buf_w, buf_h;         /* the size of the buffers below */
    uint32_t *a, *b;          /* the picture, and room for a pass's output */
    uint32_t *qa, *qb;        /* bloom's quarter-size copies */

    /* The depth effects. */
    float fog;                /* density, 0: off */
    int fog_own;              /* fog_rgb given (else glClearColor's) */
    float fog_rgb[3];
    int dof;                  /* on */
    float dof_focus, dof_range;
    uint32_t *c3;             /* dof's blurred copy */
    float *dist;              /* each pixel's distance 0..1, top row first */
};

/* ---- the colour table ---------------------------------------------------- */

/*
 * The colour table (the user's piece, co-op).
 *
 * lut[i] is what channel value i (0..255) becomes after contrast,
 * brightness and gamma, in that order, working in 0..1:
 *
 *     v = i / 255
 *     v = (v - 0.5) * contrast + 0.5      contrast around mid-grey
 *     v = v + brightness
 *     v held to 0..1
 *     v = v ^ (1 / gamma)                 gamma > 1 brightens the darks
 *     lut[i] = v * 255, rounded to the nearest whole number
 *
 * With contrast 1, brightness 0 and gamma 1 every entry is its own index.
 * Use float (powf, lrintf in <math.h>).
 */
static void build_lut(uint8_t lut[256], float contrast, float brightness, float gamma)
{
    for (int i = 0; i < 256; i++)
    {
        float v = (float)i / 255.f;
        v = (v - 0.5f) * contrast + 0.5f;
        v = v + brightness;

        if (v < 0)
            v = 0;
        
        if (v > 1.f)
            v = 1.f;

        v = powf(v, (1.f / gamma));
        lut[i] = lrintf(v * 255.f);
    }
}

/* ---- the other tables ---------------------------------------------------- */

static const uint8_t bayer4[16] = {
    0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5,
};

/* dtab[cell][v]: v quantised to n levels, the cell's threshold added
   first, so that across a 4x4 block the levels mix in the right share. */
static void build_dither(struct gl_post *p)
{
    int q = p->dither - 1;
    for (int cell = 0; cell < 16; cell++)
    {
        float t = (bayer4[cell] + 0.5f) / 16.0f;
        for (int v = 0; v < 256; v++)
        {
            int level = (int)floorf(v / 255.0f * q + t);
            if (level > q)
                level = q;
            p->dtab[cell][v] = (uint8_t)lrintf(level * 255.0f / q);
        }
    }
}

/* The vignette's tables for a picture of w x h: separable, since
   nx^2 + ny^2 is a sum. Each takes off at most v/2 of 256. */
static int build_vignette(struct gl_post *p, int w, int h)
{
    if (p->fx && p->vig_w == w && p->vig_h == h)
        return 0;
    uint16_t *fx = realloc(p->fx, (size_t)w * sizeof *fx);
    if (!fx)
        return -1;
    p->fx = fx;
    uint16_t *fy = realloc(p->fy, (size_t)h * sizeof *fy);
    if (!fy)
        return -1;
    p->fy = fy;
    for (int x = 0; x < w; x++)
    {
        float n = (x + 0.5f) / w * 2 - 1;
        fx[x] = (uint16_t)lrintf(p->vignette * n * n / 2 * 256);
    }
    for (int y = 0; y < h; y++)
    {
        float n = (y + 0.5f) / h * 2 - 1;
        fy[y] = (uint16_t)lrintf(p->vignette * n * n / 2 * 256);
    }
    p->vig_w = w;
    p->vig_h = h;
    return 0;
}

/* ---- parsing ------------------------------------------------------------- */

/* Every effect, in the order they run (lglPostEffects). */
static const LGLposteffect effects[] = {
    {"fog", 1, 0, 1, 0, 10, 2, ":RRGGBB, its colour (glClearColor's if not given)",
     "fog by distance: 1 - e^(-density x distance) of the fog's colour"},
    {"fxaa", 0, 0, 0, 0, 0, 0, NULL, "edge antialiasing (FXAA-style)"},
    {"sharpen", 1, 0, 0, 0, 2, 0.5f, NULL, "sharpening against the 4 neighbours"},
    {"dof", 1, 0, 1, 0, 1, 0.25f, ":range 0.01..1 (0.2), sharp within range/2 of the focus",
     "depth of field: sharp at this distance, blurred away from it"},
    {"blur", 1, 1, 0, 1, 8, 1, NULL, "passes of a [1 4 6 4 1] / 16 blur"},
    {"bloom", 1, 0, 0, 0, 2, 0.6f, NULL, "light spilling round the bright parts"},
    {"pixelate", 1, 1, 0, 2, 64, 4, NULL, "blocks of n x n pixels"},
    {"saturation", 1, 0, 0, 0, 4, 1, NULL, "colour: 0 is grey"},
    {"contrast", 1, 0, 0, 0, 4, 1, NULL, "around mid-grey"},
    {"brightness", 1, 0, 0, -1, 1, 0, NULL, "added"},
    {"gamma", 1, 0, 0, 0.2f, 5, 1, NULL, "v^(1/gamma)"},
    {"vignette", 1, 0, 0, 0, 1, 0.3f, NULL, "darker towards the corners"},
    {"scanlines", 1, 0, 0, 0, 1, 0.3f, NULL, "every other row darker"},
    {"dither", 1, 1, 0, 2, 64, 4, NULL, "levels a channel, 4x4 ordered dither"},
};

const LGLposteffect *lglPostEffects(int *count)
{
    if (count)
        *count = (int)(sizeof effects / sizeof effects[0]);
    return effects;
}

/* The presets (lglPostPresets): written by Claude for gears in PP4, moved
   here for the Games app's settings. */
static const LGLpostpreset presets[] = {
    {"off", ""},
    {"retro CRT", "contrast:1.2,saturation:1.3,scanlines:0.45,vignette:0.5,dither:8"},
    {"soft glow", "fxaa,bloom:0.8,brightness:0.03"},
    {"depth of field", "dof:0.64:0.03,fxaa"},
    {"fog", "fog:3:8090a0"},
    {"film", "saturation:0,contrast:1.4,gamma:0.9,vignette:0.6,dither:16"},
    {"8-bit", "pixelate:4,saturation:1.4,dither:4"},
};

const LGLpostpreset *lglPostPresets(int *count)
{
    if (count)
        *count = (int)(sizeof presets / sizeof presets[0]);
    return presets;
}

static const LGLposteffect *find_effect(const char *name)
{
    for (size_t i = 0; i < sizeof effects / sizeof effects[0]; i++)
        if (!strcmp(effects[i].name, name))
            return &effects[i];
    return NULL;
}

static int number(const char *s, float lo, float hi, float *out)
{
    char *end;
    float v = strtof(s, &end);
    if (end == s || *end || !(v >= lo && v <= hi))
        return -1;
    *out = v;
    return 0;
}

/* The chain `spec` into p (which starts with every effect off). */
static int parse(struct gl_post *p, const char *spec)
{
    char buf[SPEC_MAX];
    if (strlen(spec) >= sizeof buf)
        return -1;
    strcpy(buf, spec);
    for (char *item = strtok(buf, ","); item; item = strtok(NULL, ","))
    {
        while (*item == ' ')
            item++;
        char *end = item + strlen(item);
        while (end > item && end[-1] == ' ')
            *--end = 0;
        char *val = strchr(item, ':');
        if (val)
            *val++ = 0;
        const LGLposteffect *e = find_effect(item);
        if (!e)
            return -1;
        float v;
        /* The value from e's range and default (a whole number if e says so). */
#define VALUE() (val ? (number(val, e->min, e->max, &v) < 0 || (e->whole && v != floorf(v)) ? -1 : 0) \
                     : (v = e->def, 0))
        if (!strcmp(item, "brightness"))
        {
            if (VALUE() < 0)
                return -1;
            p->brightness = v, p->lut_on = 1;
        }
        else if (!strcmp(item, "contrast"))
        {
            if (VALUE() < 0)
                return -1;
            p->contrast = v, p->lut_on = 1;
        }
        else if (!strcmp(item, "gamma"))
        {
            if (VALUE() < 0)
                return -1;
            p->gamma = v, p->lut_on = 1;
        }
        else if (!strcmp(item, "saturation"))
        {
            if (VALUE() < 0)
                return -1;
            p->saturation = v, p->sat = 1;
        }
        else if (!strcmp(item, "vignette"))
        {
            if (VALUE() < 0)
                return -1;
            p->vignette = v, p->vig = 1;
        }
        else if (!strcmp(item, "scanlines"))
        {
            if (VALUE() < 0)
                return -1;
            p->scanlines = v, p->scan = 1;
        }
        else if (!strcmp(item, "dither"))
        {
            if (VALUE() < 0)
                return -1;
            p->dither = (int)v;
        }
        else if (!strcmp(item, "fxaa"))
        {
            if (val)
                return -1;
            p->fxaa = 1;
        }
        else if (!strcmp(item, "sharpen"))
        {
            if (VALUE() < 0)
                return -1;
            p->sharpen = v;
        }
        else if (!strcmp(item, "blur"))
        {
            if (VALUE() < 0)
                return -1;
            p->blur = (int)v;
        }
        else if (!strcmp(item, "bloom"))
        {
            if (VALUE() < 0)
                return -1;
            p->bloom = v;
        }
        else if (!strcmp(item, "pixelate"))
        {
            if (VALUE() < 0)
                return -1;
            p->pixelate = (int)v;
        }
        else if (!strcmp(item, "fog"))
        {
            /* fog[:density[:RRGGBB]] */
            char *hex = val ? strchr(val, ':') : NULL;
            if (hex)
                *hex++ = 0;
            if (VALUE() < 0 || v <= 0)
                return -1;
            p->fog = v;
            if (hex)
            {
                char *end;
                unsigned long rgb = strtoul(hex, &end, 16);
                if (strlen(hex) != 6 || *end)
                    return -1;
                p->fog_own = 1;
                p->fog_rgb[0] = ((rgb >> 16) & 0xFF) / 255.0f;
                p->fog_rgb[1] = ((rgb >> 8) & 0xFF) / 255.0f;
                p->fog_rgb[2] = (rgb & 0xFF) / 255.0f;
            }
        }
        else if (!strcmp(item, "dof"))
        {
            /* dof[:focus[:range]] */
            char *r = val ? strchr(val, ':') : NULL;
            if (r)
                *r++ = 0;
            if (VALUE() < 0)
                return -1;
            p->dof_focus = v;
            p->dof_range = 0.2f;
            if (r && (number(r, 0.01f, 1, &v) < 0 || (p->dof_range = v, 0)))
                return -1;
            p->dof = 1;
        }
#undef VALUE
    }
    return 0;
}

int lglSetPost(LGLcontext *c, const char *spec)
{
    if (!c)
        return -1;
    if (!spec || !*spec)
    {
        gl_post_free(c);
        return 0;
    }
    struct gl_post *p = calloc(1, sizeof *p);
    if (!p)
        return -1;
    p->contrast = p->gamma = p->saturation = 1;
    if (parse(p, spec) < 0)
    {
        free(p);
        return -1; /* the old chain stays */
    }
    strcpy(p->spec, spec);
    build_lut(p->lut, p->contrast, p->brightness, p->gamma);
    p->sat256 = (int)lrintf(p->saturation * 256);
    p->scan256 = (int)lrintf((1 - p->scanlines) * 256);
    if (p->dither)
        build_dither(p);
    if ((p->fog > 0 || p->dof) && !c->depth)
    {
        free(p);
        return -1; /* no depth buffer to work from */
    }
    p->passes = p->fxaa || p->sharpen > 0 || p->blur || p->bloom > 0 || p->pixelate ||
                p->fog > 0 || p->dof;
    gl_post_free(c);
    c->post = p;
    return 0;
}

void lglSetPostDepth(LGLcontext *c, float near_plane, float far_plane)
{
    if (!c)
        return;
    c->post_near = near_plane;
    c->post_far = far_plane;
}

void lglSetPostCallback(LGLcontext *c, LGLpostfn fn, void *user)
{
    if (!c)
        return;
    c->post_fn = fn;
    c->post_user = user;
}

const char *lglGetPost(LGLcontext *c)
{
    return c && c->post ? c->post->spec : "";
}

void gl_post_free(gl_context *c)
{
    if (!c->post)
        return;
    free(c->post->fx);
    free(c->post->fy);
    free(c->post->a);
    free(c->post->b);
    free(c->post->qa);
    free(c->post->qb);
    free(c->post->c3);
    free(c->post->dist);
    free(c->post);
    c->post = NULL;
}

/* ---- helpers --------------------------------------------------------------- */

static inline int clamp255(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* ---- the pass effects ----------------------------------------------------- */

#define R(p) ((int)((p) >> 16) & 0xFF)
#define G(p) ((int)((p) >> 8) & 0xFF)
#define B(p) ((int)(p) & 0xFF)
#define RGB(r, g, b) ((uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))

static inline int luma(uint32_t p)
{
    return (77 * R(p) + 150 * G(p) + 29 * B(p)) >> 8;
}

/*
 * One line of the blur (the user's piece, co-op).
 *
 * n pixels, each `step` apart (1 along a row, the width down a column),
 * in `in` and in `out` alike. Each channel of out[k * step] is
 *
 *     (1 * c[k-2] + 4 * c[k-1] + 6 * c[k] + 4 * c[k+1] + 1 * c[k+2] + 8) >> 4
 *
 * with c[j] that channel of in[j * step], in whole numbers (the + 8
 * rounds; >> 4 divides by 16, what the weights add up to). Past the ends
 * the end pixel counts again: j < 0 reads c[0], j >= n reads c[n - 1], so
 * a line of one colour stays that colour, ends and all. Pixels are
 * 0x00RRGGBB: R(), G(), B() and RGB() above take them apart and put them
 * together. in and out never overlap.
 */
static void blur_line(const uint32_t *in, uint32_t *out, int n, ptrdiff_t step)
{
    static const int multiplier_array[] = {1, 4, 6, 4, 1};
    for (int k = 0; k < n; k++) {
        int r = 0, g = 0, b = 0;
        for (int t=-2; t <= 2;t++) {
            int j = k + t;
            if (j < 0) j = 0;
            if (j > n - 1) j = n - 1;

            uint32_t p = in[j*step];
            r += R(p) * multiplier_array[t + 2];
            g += G(p) * multiplier_array[t + 2];
            b += B(p) * multiplier_array[t + 2];
        }

        out[k*step] = RGB((r + 8) >> 4, (g + 8) >> 4, (b + 8) >> 4);
        
    }
}

/* One blur pass over a w x h picture: across into tmp, then down back. */
static void blur_pass(uint32_t *img, uint32_t *tmp, int w, int h)
{
    for (int y = 0; y < h; y++)
        blur_line(img + (size_t)y * w, tmp + (size_t)y * w, w, 1);
    for (int x = 0; x < w; x++)
        blur_line(tmp + x, img + x, h, w);
}

/* The pixel at (x, y), the nearest edge pixel outside the picture. */
static inline uint32_t px(const uint32_t *img, int w, int h, int x, int y)
{
    x = x < 0 ? 0 : x >= w ? w - 1 : x;
    y = y < 0 ? 0 : y >= h ? h - 1 : y;
    return img[(size_t)y * w + x];
}

static void fxaa_pass(const uint32_t *in, uint32_t *out, int w, int h)
{
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            uint32_t c = in[(size_t)y * w + x];
            uint32_t pn = px(in, w, h, x, y - 1), ps = px(in, w, h, x, y + 1);
            uint32_t pe = px(in, w, h, x + 1, y), pw = px(in, w, h, x - 1, y);
            int lc = luma(c), ln = luma(pn), ls = luma(ps), le = luma(pe), lw = luma(pw);
            int lmax = lc, lmin = lc;
            int around[4] = {ln, ls, le, lw};
            for (int i = 0; i < 4; i++)
            {
                if (around[i] > lmax)
                    lmax = around[i];
                if (around[i] < lmin)
                    lmin = around[i];
            }
            /* Too little contrast to be an edge (FXAA's thresholds: an
               eighth of the brightest, and at least 8 of 255). */
            int range = lmax - lmin;
            if (range < (lmax / 8 > 8 ? lmax / 8 : 8))
            {
                out[(size_t)y * w + x] = c;
                continue;
            }
            /* The edge's direction: a big change down means the edge runs
               across, so the neighbour to blend with is above or below. */
            uint32_t nb;
            if (abs(ln + ls - 2 * lc) >= abs(le + lw - 2 * lc))
                nb = abs(ln - lc) >= abs(ls - lc) ? pn : ps;
            else
                nb = abs(le - lc) >= abs(lw - lc) ? pe : pw;
            /* How much: the more the pixel differs from its neighbours'
               average, the more (squared, as FXAA's subpixel term); at
               most 3/8 of the way. */
            float sub = fabsf((ln + ls + le + lw) / 4.0f - lc) / range;
            if (sub > 1)
                sub = 1;
            int k = (int)lrintf(sub * sub * 0.375f * 256);
            out[(size_t)y * w + x] = RGB(R(c) + (((R(nb) - R(c)) * k) >> 8),
                                         G(c) + (((G(nb) - G(c)) * k) >> 8),
                                         B(c) + (((B(nb) - B(c)) * k) >> 8));
        }
    }
}

static void sharpen_pass(const uint32_t *in, uint32_t *out, int w, int h, float amount)
{
    int a = (int)lrintf(amount * 256);
    for (int y = 0; y < h; y++)
    {
        for (int x = 0; x < w; x++)
        {
            uint32_t c = in[(size_t)y * w + x];
            uint32_t n4[4] = {px(in, w, h, x, y - 1), px(in, w, h, x, y + 1),
                              px(in, w, h, x - 1, y), px(in, w, h, x + 1, y)};
            int ch[3];
            for (int k = 0; k < 3; k++)
            {
                int sh = 16 - 8 * k;
                int v = (int)(c >> sh) & 0xFF, sum = 0;
                for (int i = 0; i < 4; i++)
                    sum += (int)(n4[i] >> sh) & 0xFF;
                /* a / 256 * (4v - sum) / 4 */
                ch[k] = clamp255(v + ((a * (4 * v - sum)) >> 10));
            }
            out[(size_t)y * w + x] = RGB(ch[0], ch[1], ch[2]);
        }
    }
}

#define BLOOM_FROM 153 /* 60% */

static void bloom_pass(struct gl_post *p, uint32_t *img, int w, int h)
{
    int qw = (w + 3) / 4, qh = (h + 3) / 4;
    static int bright[256]; /* what is above BLOOM_FROM, stretched to 0..255 */
    if (!bright[255])
        for (int v = 0; v < 256; v++)
            bright[v] = v > BLOOM_FROM ? (v - BLOOM_FROM) * 255 / (255 - BLOOM_FROM) : 0;
    /* That, averaged over 4x4 blocks. */
    for (int qy = 0; qy < qh; qy++)
    {
        for (int qx = 0; qx < qw; qx++)
        {
            int sum[3] = {0, 0, 0}, n = 0;
            for (int y = qy * 4; y < qy * 4 + 4 && y < h; y++)
            {
                for (int x = qx * 4; x < qx * 4 + 4 && x < w; x++)
                {
                    uint32_t c = img[(size_t)y * w + x];
                    sum[0] += bright[R(c)];
                    sum[1] += bright[G(c)];
                    sum[2] += bright[B(c)];
                    n++;
                }
            }
            p->qa[(size_t)qy * qw + qx] = RGB(sum[0] / n, sum[1] / n, sum[2] / n);
        }
    }
    blur_pass(p->qa, p->qb, qw, qh);
    blur_pass(p->qa, p->qb, qw, qh);
    /* Back to full size (bilinear), added times the strength. */
    int s = (int)lrintf(p->bloom * 256);
    /* A full-size pixel's place in the quarter-size copy is
       (x + 0.5) / 4 - 0.5 = (2x - 3) / 8: in eighths, so the whole part
       and the fraction (of 256) come out exactly in integers. */
    for (int y = 0; y < h; y++)
    {
        int ny = 2 * y - 3;
        int y0 = ny >= 0 ? ny / 8 : -((7 - ny) / 8);
        int ty = (ny - 8 * y0) * 32;
        for (int x = 0; x < w; x++)
        {
            int nx = 2 * x - 3;
            int x0 = nx >= 0 ? nx / 8 : -((7 - nx) / 8);
            int tx = (nx - 8 * x0) * 32;
            uint32_t q00 = px(p->qa, qw, qh, x0, y0), q10 = px(p->qa, qw, qh, x0 + 1, y0);
            uint32_t q01 = px(p->qa, qw, qh, x0, y0 + 1), q11 = px(p->qa, qw, qh, x0 + 1, y0 + 1);
            uint32_t c = img[(size_t)y * w + x];
            int ch[3];
            for (int k = 0; k < 3; k++)
            {
                int sh = 16 - 8 * k;
                int a = (int)(q00 >> sh) & 0xFF, b = (int)(q10 >> sh) & 0xFF;
                int cc = (int)(q01 >> sh) & 0xFF, d = (int)(q11 >> sh) & 0xFF;
                int top = a * (256 - tx) + b * tx, bot = cc * (256 - tx) + d * tx;
                int v = (top * (256 - ty) + bot * ty) >> 16;
                ch[k] = clamp255(((int)(c >> sh) & 0xFF) + ((v * s) >> 8));
            }
            img[(size_t)y * w + x] = RGB(ch[0], ch[1], ch[2]);
        }
    }
}

static void pixelate_pass(uint32_t *img, int w, int h, int n)
{
    for (int by = 0; by < h; by += n)
    {
        for (int bx = 0; bx < w; bx += n)
        {
            int ye = by + n < h ? by + n : h, xe = bx + n < w ? bx + n : w;
            int sum[3] = {0, 0, 0}, cnt = (ye - by) * (xe - bx);
            for (int y = by; y < ye; y++)
            {
                for (int x = bx; x < xe; x++)
                {
                    uint32_t c = img[(size_t)y * w + x];
                    sum[0] += R(c), sum[1] += G(c), sum[2] += B(c);
                }
            }
            uint32_t avg = RGB((sum[0] + cnt / 2) / cnt, (sum[1] + cnt / 2) / cnt,
                               (sum[2] + cnt / 2) / cnt);
            for (int y = by; y < ye; y++)
                for (int x = bx; x < xe; x++)
                    img[(size_t)y * w + x] = avg;
        }
    }
}

/* ---- the depth effects ----------------------------------------------------- */

/*
 * How blurred a pixel is, for depth of field (the user's piece, co-op).
 *
 * d is the pixel's distance (0 at the near plane, 1 at the far one),
 * focus the distance that is sharp, range how far from it the blur grows.
 * Return 0 (sharp) to 1 (fully blurred):
 *
 *     t = (|d - focus| - range / 2) / range, held to 0..1
 *     return t * t * (3 - 2 * t)          ("smoothstep": no hard edge
 *                                          where the blur starts or ends)
 *
 * So everything within range / 2 of the focus is sharp, everything past
 * 1.5 * range from it fully blurred, and in between it eases in.
 * (fabsf is in <math.h>.)
 */
static float dof_amount(float d, float focus, float range)
{
    float t = (fabsf(d - focus) - range / 2.f) / range;
    t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
    return t * t * (3.f - 2.f * t);
}

/* Each pixel's distance, 0 near to 1 far, top row first (see
   lglSetPostDepth in <GL/lept.h>). */
static void distances(gl_context *c, struct gl_post *p)
{
    const float *P = c->projection.m[c->projection.depth];
    float span = c->far_val - c->near_val;
    float n = 0, f = 0;
    int persp = 0;
    if (c->post_far > c->post_near && c->post_near > 0)
    {
        n = c->post_near, f = c->post_far, persp = 1;
    }
    else if (fabsf(P[11] + 1) < 1e-6f && P[15] == 0 && fabsf(P[10] - 1) > 1e-6f &&
             fabsf(P[10] + 1) > 1e-6f)
    {
        n = P[14] / (P[10] - 1);
        f = P[14] / (P[10] + 1);
        persp = n > 0 && f > n;
    }
    for (int y = 0; y < c->height; y++)
    {
        const float *row = c->depth + (size_t)(c->height - 1 - y) * c->width;
        float *out = p->dist + (size_t)y * c->width;
        for (int x = 0; x < c->width; x++)
        {
            float z = span != 0 ? (row[x] - c->near_val) / span : row[x];
            float d = z;
            if (persp)
            {
                /* Window depth -> the eye's distance -> 0..1 between the
                   planes: the inverse of the perspective projection. */
                float zn = 2 * z - 1;
                float denom = (f + n) - zn * (f - n);
                float dist = denom > 0 ? 2 * f * n / denom : f;
                d = (dist - n) / (f - n);
            }
            out[x] = d < 0 ? 0 : d > 1 ? 1 : d;
        }
    }
}

static void fog_pass(gl_context *c, struct gl_post *p, int w, int h)
{
    const float *col = p->fog_own ? p->fog_rgb : c->clear_color;
    int fc[3];
    for (int k = 0; k < 3; k++)
        fc[k] = (int)lrintf((col[k] < 0 ? 0 : col[k] > 1 ? 1 : col[k]) * 255);
    /* The fog's share, 1 - e^(-density * distance), of 65536, for 1024
       steps of distance: no expf a pixel. */
    int share[1025];
    for (int i = 0; i <= 1024; i++)
        share[i] = (int)lrintf((1 - expf(-p->fog * i / 1024.0f)) * 65536);
    for (size_t i = 0; i < (size_t)w * h; i++)
    {
        int f = share[(int)(p->dist[i] * 1024 + 0.5f)];
        uint32_t px = p->a[i];
        int r = R(px) + (((fc[0] - R(px)) * f + 32768) >> 16);
        int g = G(px) + (((fc[1] - G(px)) * f + 32768) >> 16);
        int b = B(px) + (((fc[2] - B(px)) * f + 32768) >> 16);
        p->a[i] = RGB(r, g, b);
    }
}

/* Depth of field: a copy blurred twice, mixed in by dof_amount. */
static void dof_pass(struct gl_post *p, int w, int h)
{
    size_t n = (size_t)w * h;
    memcpy(p->c3, p->a, n * sizeof *p->c3);
    blur_pass(p->c3, p->b, w, h);
    blur_pass(p->c3, p->b, w, h);
    for (size_t i = 0; i < n; i++)
    {
        float t = dof_amount(p->dist[i], p->dof_focus, p->dof_range);
        if (t <= 0)
            continue;
        int k = (int)lrintf(t * 256);
        uint32_t s = p->a[i], b = p->c3[i];
        p->a[i] = RGB(R(s) + (((R(b) - R(s)) * k) >> 8), G(s) + (((G(b) - G(s)) * k) >> 8),
                      B(s) + (((B(b) - B(s)) * k) >> 8));
    }
}

/* The buffers for a w x h picture. 0, or -1 without memory. */
static int buffers(struct gl_post *p, int w, int h)
{
    if (p->a && p->buf_w == w && p->buf_h == h)
        return 0;
    size_t n = (size_t)w * h, q = (size_t)((w + 3) / 4) * ((h + 3) / 4);
    uint32_t *a = malloc(n * 4), *b = malloc(n * 4), *qa = malloc(q * 4), *qb = malloc(q * 4);
    uint32_t *c3 = malloc(n * 4);
    float *dist = malloc(n * sizeof *dist);
    if (!a || !b || !qa || !qb || !c3 || !dist)
    {
        free(a), free(b), free(qa), free(qb), free(c3), free(dist);
        return -1;
    }
    free(p->a), free(p->b), free(p->qa), free(p->qb), free(p->c3), free(p->dist);
    p->a = a, p->b = b, p->qa = qa, p->qb = qb, p->c3 = c3, p->dist = dist;
    p->buf_w = w, p->buf_h = h;
    return 0;
}

/* The pass effects on p->a, in their order, then the program's own. */
static void run_passes(gl_context *c, struct gl_post *p, int w, int h)
{
    uint32_t *t;
    int have_dist = c->depth && (p->fog > 0 || p->dof || c->post_fn);
    if (have_dist)
        distances(c, p);
    if (p->fog > 0)
        fog_pass(c, p, w, h);
    if (p->fxaa)
    {
        fxaa_pass(p->a, p->b, w, h);
        t = p->a, p->a = p->b, p->b = t;
    }
    if (p->sharpen > 0)
    {
        sharpen_pass(p->a, p->b, w, h, p->sharpen);
        t = p->a, p->a = p->b, p->b = t;
    }
    if (p->dof)
        dof_pass(p, w, h);
    for (int i = 0; i < p->blur; i++)
        blur_pass(p->a, p->b, w, h);
    if (p->bloom > 0)
        bloom_pass(p, p->a, w, h);
    if (p->pixelate)
        pixelate_pass(p->a, w, h, p->pixelate);
    if (c->post_fn)
        c->post_fn(p->a, have_dist ? p->dist : NULL, w, h, c->post_user);
}

/* ---- the copy ------------------------------------------------------------ */

/* The pixel-by-pixel effects, from src (row y at src + y * sstep, top row
   first) into dst: w x h of a picture of c's size. */
static void fused(gl_context *c, const uint32_t *src, ptrdiff_t sstep, uint32_t *dst, int stride,
                  int w, int h)
{
    struct gl_post *p = c->post;
    int vig = p->vig && build_vignette(p, c->width, c->height) == 0;
    for (int y = 0; y < h; y++)
    {
        const uint32_t *row = src + y * sstep;
        uint32_t *out = dst + (size_t)y * stride;
        int row256 = p->scan && (y & 1) ? p->scan256 : 256;
        int fy = vig ? p->fy[y] : 0;
        const uint8_t *drow = p->dither ? p->dtab[(y & 3) * 4] : NULL;
        for (int x = 0; x < w; x++)
        {
            uint32_t s = row[x];
            int r = R(s), g = G(s), b = B(s);
            if (p->sat)
            {
                int l = (77 * r + 150 * g + 29 * b) >> 8;
                r = clamp255(l + (((r - l) * p->sat256) >> 8));
                g = clamp255(l + (((g - l) * p->sat256) >> 8));
                b = clamp255(l + (((b - l) * p->sat256) >> 8));
            }
            if (p->lut_on)
            {
                r = p->lut[r];
                g = p->lut[g];
                b = p->lut[b];
            }
            int f = row256;
            if (vig)
                f = f * (256 - p->fx[x] - fy) >> 8;
            if (f != 256)
            {
                r = r * f >> 8;
                g = g * f >> 8;
                b = b * f >> 8;
            }
            if (drow)
            {
                const uint8_t *d = drow + (size_t)(x & 3) * 256;
                r = d[r];
                g = d[g];
                b = d[b];
            }
            out[x] = RGB(r, g, b);
        }
    }
}

/* lglCopyToXRGB with the chain: w x h of the picture, top row first. */
void gl_post_copy(gl_context *c, uint32_t *dst, int stride, int w, int h)
{
    if (!c->post)
    {
        /* Only a callback: an empty chain to hold the buffers. */
        struct gl_post *e = calloc(1, sizeof *e);
        if (!e)
            return;
        e->contrast = e->gamma = e->saturation = 1;
        c->post = e;
    }
    struct gl_post *p = c->post;
    const uint32_t *bottom_up = c->color + (size_t)(c->height - 1) * c->width;
    if (!(p->passes || c->post_fn) || buffers(p, c->width, c->height) < 0)
    {
        fused(c, bottom_up, -(ptrdiff_t)c->width, dst, stride, w, h);
        return;
    }
    for (int y = 0; y < c->height; y++) /* top row first, alpha dropped */
    {
        const uint32_t *row = bottom_up - (size_t)y * c->width;
        uint32_t *out = p->a + (size_t)y * c->width;
        for (int x = 0; x < c->width; x++)
            out[x] = row[x] & 0x00FFFFFFu;
    }
    run_passes(c, p, c->width, c->height);
    fused(c, p->a, c->width, dst, stride, w, h);
}
