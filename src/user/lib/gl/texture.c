/*
 * Texturing: texture objects (glGenTextures, glBindTexture), their images
 * (glTexImage2D and friends), parameters (filters, wrap modes), the
 * texture environment (how a texel combines with the fragment's colour),
 * texture coordinate generation (glTexGen) and sampling.
 *
 * Sampling. A fragment's texture coordinates (s, t) say where in the
 * image it is, 0..1 across. How many texels one pixel spans decides the
 * filter: the level of detail lambda = log2(rho), rho being the texture
 * distance one pixel step covers (from the rasterizer's derivatives).
 *
 *   lambda <= 0   magnification: GL_TEXTURE_MAG_FILTER on level 0
 *   lambda > 0    minification: GL_TEXTURE_MIN_FILTER; the mipmap modes
 *                 pick level lambda (each level half the size of the one
 *                 before), the nearest one or a blend of the two around it
 *
 *   GL_NEAREST    the texel the point falls in
 *   GL_LINEAR     the four texels around it, weighted by distance
 *
 * Outside 0..1, GL_REPEAT wraps around; GL_CLAMP holds the coordinate to
 * 0..1, and linear filtering at the edge then mixes in the border colour;
 * GL_CLAMP_TO_EDGE (GL 1.2, accepted) never leaves the image.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

/* ---- objects ----------------------------------------------------------- */

static void texture_check(struct gl_texture *t);

static void texture_defaults(struct gl_texture *t, GLuint name)
{
    memset(t, 0, sizeof *t);
    t->name = name;
    t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
    t->mag_filter = GL_LINEAR;
    t->wrap_s = t->wrap_t = GL_REPEAT;
    t->priority = 1.0f;
    t->base_format = GL_RGBA;
}

static void free_images(struct gl_texture *t)
{
    for (int i = 0; i < GL_MAX_TEXTURE_LEVELS; i++) {
        free(t->level[i].texels);
        t->level[i].texels = NULL;
    }
}

void gl_texture_init(gl_context *c)
{
    texture_defaults(&c->default_1d, 0);
    texture_defaults(&c->default_2d, 0);
    c->default_1d.target = GL_TEXTURE_1D;
    c->default_2d.target = GL_TEXTURE_2D;
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
        struct gl_texunit *tu = &c->unit[u];
        tu->bound_1d = &c->default_1d;
        tu->bound_2d = &c->default_2d;
        tu->env_mode = GL_MODULATE;
        for (int i = 0; i < 4; i++) {
            tu->texgen[i].mode = GL_EYE_LINEAR;
            memset(tu->texgen[i].object_plane, 0, sizeof tu->texgen[i].object_plane);
            memset(tu->texgen[i].eye_plane, 0, sizeof tu->texgen[i].eye_plane);
        }
        /* s = x, t = y by default. */
        tu->texgen[0].object_plane[0] = tu->texgen[0].eye_plane[0] = 1.0f;
        tu->texgen[1].object_plane[1] = tu->texgen[1].eye_plane[1] = 1.0f;
        /* GL_COMBINE_EXT's defaults: the texture times the colour before. */
        struct gl_combine *cb = &tu->combine;
        cb->func_rgb = cb->func_alpha = GL_MODULATE;
        static const GLenum src[3] = { GL_TEXTURE, GL_PREVIOUS_EXT, GL_CONSTANT_EXT };
        for (int i = 0; i < 3; i++) {
            cb->source_rgb[i] = cb->source_alpha[i] = src[i];
            cb->operand_rgb[i] = i < 2 ? GL_SRC_COLOR : GL_SRC_ALPHA;
            cb->operand_alpha[i] = GL_SRC_ALPHA;
        }
        cb->scale_rgb = cb->scale_alpha = 1.0f;
    }
}

void gl_texture_free(gl_context *c)
{
    free_images(&c->default_1d);
    free_images(&c->default_2d);
    for (int h = 0; h < GL_TEX_HASH; h++) {
        struct gl_texture *t = c->tex_hash[h];
        while (t) {
            struct gl_texture *next = t->next;
            free_images(t);
            free(t);
            t = next;
        }
        c->tex_hash[h] = NULL;
    }
}

static struct gl_texture *lookup(gl_context *c, GLuint name)
{
    for (struct gl_texture *t = c->tex_hash[name % GL_TEX_HASH]; t; t = t->next)
        if (t->name == name)
            return t;
    return NULL;
}

static struct gl_texture *create(gl_context *c, GLuint name)
{
    struct gl_texture *t = malloc(sizeof *t);
    if (!t)
        return NULL;
    texture_defaults(t, name);
    t->next = c->tex_hash[name % GL_TEX_HASH];
    c->tex_hash[name % GL_TEX_HASH] = t;
    return t;
}

void GLAPIENTRY glGenTextures(GLsizei n, GLuint *names)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (n < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    /* Names not in use; they become textures when first bound. */
    for (GLsizei i = 0; i < n; i++) {
        if (!c->next_tex_name)
            c->next_tex_name = 1;
        while (lookup(c, c->next_tex_name))
            c->next_tex_name++;
        struct gl_texture *t = create(c, c->next_tex_name);
        if (!t) { gl_error(c, GL_OUT_OF_MEMORY); return; }
        names[i] = c->next_tex_name++;
    }
}

void GLAPIENTRY glDeleteTextures(GLsizei n, const GLuint *names)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (n < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < n; i++) {
        GLuint name = names[i];
        if (name == 0)
            continue;
        struct gl_texture **pp = &c->tex_hash[name % GL_TEX_HASH];
        while (*pp && (*pp)->name != name)
            pp = &(*pp)->next;
        struct gl_texture *t = *pp;
        if (!t)
            continue;
        /* A bound texture that is deleted leaves texture 0 bound, on
           every unit. */
        for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
            if (c->unit[u].bound_1d == t) c->unit[u].bound_1d = &c->default_1d;
            if (c->unit[u].bound_2d == t) c->unit[u].bound_2d = &c->default_2d;
        }
        *pp = t->next;
        free_images(t);
        free(t);
    }
}

void GLAPIENTRY glBindTexture(GLenum target, GLuint name)
{
    GET_CONTEXT();
    LIST_SAVE(OP_BIND_TEXTURE, AE(target), AU(name));
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    struct gl_texture *t;
    if (name == 0) {
        t = target == GL_TEXTURE_1D ? &c->default_1d : &c->default_2d;
    } else {
        t = lookup(c, name);
        if (!t && !(t = create(c, name))) {
            gl_error(c, GL_OUT_OF_MEMORY);
            return;
        }
        if (t->target && t->target != target) {
            gl_error(c, GL_INVALID_OPERATION);  /* a texture keeps its first target */
            return;
        }
        t->target = target;
    }
    if (target == GL_TEXTURE_1D) TU(c)->bound_1d = t;
    else TU(c)->bound_2d = t;
}

struct gl_texture *gl_texture_lookup(gl_context *c, GLenum target, GLuint name)
{
    if (name == 0)
        return target == GL_TEXTURE_1D ? &c->default_1d : &c->default_2d;
    struct gl_texture *t = lookup(c, name);
    if (t && t->target && t->target != target)
        return NULL;
    return t;
}

void gl_texture_params_changed(struct gl_texture *t)
{
    texture_check(t);
}

GLboolean GLAPIENTRY glIsTexture(GLuint name)
{
    GET_CONTEXT(GL_FALSE);
    OUTSIDE_BEGIN(GL_FALSE);
    struct gl_texture *t = name ? lookup(c, name) : NULL;
    return t && t->target ? GL_TRUE : GL_FALSE;
}

GLboolean GLAPIENTRY glAreTexturesResident(GLsizei n, const GLuint *names, GLboolean *res)
{
    GET_CONTEXT(GL_FALSE);
    OUTSIDE_BEGIN(GL_FALSE);
    (void)res;
    for (GLsizei i = 0; i < n; i++)
        if (!names[i] || !lookup(c, names[i])) {
            gl_error(c, GL_INVALID_VALUE);
            return GL_FALSE;
        }
    return GL_TRUE;     /* all in memory: res is left alone, as the spec says */
}

void GLAPIENTRY glPrioritizeTextures(GLsizei n, const GLuint *names, const GLclampf *prio)
{
    GET_CONTEXT();
    if (c->list_mode) {
        /* The names, then the priorities, in one block. */
        size_t bytes = n > 0 ? (size_t)n * (sizeof *names + sizeof *prio) : 0;
        uint8_t *buf = bytes ? malloc(bytes) : NULL;
        if (bytes && !buf) { gl_error(c, GL_OUT_OF_MEMORY); return; }
        if (buf) {
            memcpy(buf, names, (size_t)n * sizeof *names);
            memcpy(buf + (size_t)n * sizeof *names, prio, (size_t)n * sizeof *prio);
        }
        const union gl_arg a[] = { AI(n) };
        int compile_only = gl_list_save_blob(c, OP_PRIORITIZE_TEXTURES, 1, a, buf, bytes);
        free(buf);
        if (compile_only) return;
    }
    OUTSIDE_BEGIN();
    for (GLsizei i = 0; i < n; i++) {
        struct gl_texture *t = names[i] ? lookup(c, names[i]) : NULL;
        if (t)
            t->priority = gl_clampf(prio[i]);
    }
}

/* ---- images ------------------------------------------------------------ */

/* The base format an internal format stands for; 0 if it is none. */
static GLenum base_format(GLint f)
{
    switch (f) {
    case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16:
        return GL_ALPHA;
    case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8:
    case GL_LUMINANCE12: case GL_LUMINANCE16:
        return GL_LUMINANCE;
    case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2:
    case GL_LUMINANCE8_ALPHA8: case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12:
    case GL_LUMINANCE16_ALPHA16:
        return GL_LUMINANCE_ALPHA;
    case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12:
    case GL_INTENSITY16:
        return GL_INTENSITY;
    case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8:
    case GL_RGB10: case GL_RGB12: case GL_RGB16:
        return GL_RGB;
    case 4: case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8:
    case GL_RGB10_A2: case GL_RGBA12: case GL_RGBA16:
        return GL_RGBA;
    }
    return 0;
}

/* An RGBA colour as a texel of the given base format. */
static uint32_t to_texel(GLenum base, const float *rgba)
{
    float v[4];
    switch (base) {
    case GL_ALPHA:           v[0] = v[1] = v[2] = 0; v[3] = rgba[3]; break;
    case GL_LUMINANCE:       v[0] = v[1] = v[2] = rgba[0]; v[3] = 1; break;
    case GL_LUMINANCE_ALPHA: v[0] = v[1] = v[2] = rgba[0]; v[3] = rgba[3]; break;
    case GL_INTENSITY:       v[0] = v[1] = v[2] = v[3] = rgba[0]; break;
    case GL_RGB:             v[0] = rgba[0]; v[1] = rgba[1]; v[2] = rgba[2]; v[3] = 1; break;
    default:                 memcpy(v, rgba, sizeof v); break;
    }
    return gl_pack_color(v);
}

static int is_pow2(int n)
{
    return n > 0 && (n & (n - 1)) == 0;
}

static struct gl_texture *bound(gl_context *c, GLenum target)
{
    if (target == GL_TEXTURE_1D) return TU(c)->bound_1d;
    if (target == GL_TEXTURE_2D) return TU(c)->bound_2d;
    return NULL;
}

/* Is texture t usable with its filters (GL 1.1, 3.8.9)? With a mipmap
   filter, every level down to 1x1 must be there, each half the size of
   the one before, all of one internal format. */
static void texture_check(struct gl_texture *t)
{
    const struct gl_teximage *l0 = &t->level[0];
    t->complete = 0;
    if (!l0->texels || l0->width <= 0 || l0->height <= 0)
        return;
    t->base_format = base_format(l0->internal_format);
    if (t->min_filter == GL_NEAREST || t->min_filter == GL_LINEAR) {
        t->complete = 1;
        return;
    }
    int w = l0->width, h = l0->height;
    for (int i = 1; w > 1 || h > 1; i++) {
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        const struct gl_teximage *l = &t->level[i];
        if (i >= GL_MAX_TEXTURE_LEVELS || !l->texels || l->width != w || l->height != h ||
            l->internal_format != l0->internal_format || l->border != l0->border)
            return;
    }
    t->complete = 1;
}

/* Checks for glTexImage: the texture, or NULL with the error set. */
static struct gl_texture *image_target(gl_context *c, GLenum target, GLint level, GLint ifmt,
                                       GLsizei w, GLsizei h, GLint border)
{
    struct gl_texture *t = bound(c, target);
    if (!t) { gl_error(c, GL_INVALID_ENUM); return NULL; }
    if (level < 0 || level >= GL_MAX_TEXTURE_LEVELS || !base_format(ifmt) ||
        (border != 0 && border != 1) || w < 2 * border || h < 2 * border ||
        w - 2 * border > LGL_MAX_TEXTURE_SIZE || h - 2 * border > LGL_MAX_TEXTURE_SIZE ||
        (w - 2 * border && !is_pow2(w - 2 * border)) || (h - 2 * border && !is_pow2(h - 2 * border))) {
        gl_error(c, GL_INVALID_VALUE);
        return NULL;
    }
    return t;
}

/* Make level `level` of t a w x h image (without its border). */
static struct gl_teximage *set_level(gl_context *c, struct gl_texture *t, GLint level,
                                     GLint ifmt, int w, int h, int border)
{
    struct gl_teximage *l = &t->level[level];
    free(l->texels);
    l->texels = NULL;
    l->width = w;
    l->height = h;
    l->internal_format = ifmt;
    l->border = border;
    if (w > 0 && h > 0) {
        l->texels = calloc((size_t)w * h, sizeof(uint32_t));
        if (!l->texels) {
            gl_error(c, GL_OUT_OF_MEMORY);
            l->width = l->height = 0;
        }
    }
    texture_check(t);
    return l;
}

/* Fill a rectangle of a level from client memory. (x0, y0): where in the
   level; `skip`: border texels to leave out of the source. */
static void upload(gl_context *c, struct gl_teximage *l, int x0, int y0, int w, int h, int skip,
                   GLenum format, GLenum type, const void *pixels)
{
    if (!pixels || !l->texels)
        return;
    struct gl_image_ref im;
    if (!gl_image_setup(&im, pixels, w + 2 * skip, h + 2 * skip, format, type, &c->unpack))
        return;
    GLenum base = base_format(l->internal_format);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float rgba[4];
            gl_image_read(&im, x + skip, y + skip, rgba);
            gl_pixel_transfer(c, rgba);
            l->texels[(size_t)(y0 + y) * l->width + x0 + x] = to_texel(base, rgba);
        }
}

/* GL_SGIS_generate_mipmap: every level below 0 made from the one above
   it, each texel the average of the 2x2 above (texels hold 8-bit
   channels, averaged one by one). */
static void generate_mipmaps(gl_context *c, struct gl_texture *t)
{
    const struct gl_teximage *l0 = &t->level[0];
    if (!l0->texels)
        return;
    int w = l0->width, h = l0->height;
    for (int i = 1; (w > 1 || h > 1) && i < GL_MAX_TEXTURE_LEVELS; i++) {
        int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        struct gl_teximage *l = set_level(c, t, i, l0->internal_format, nw, nh, l0->border);
        const struct gl_teximage *src = &t->level[i - 1];
        if (!l->texels || !src->texels)
            return;
        for (int y = 0; y < nh; y++) {
            int y0 = 2 * y < h ? 2 * y : h - 1, y1 = 2 * y + 1 < h ? 2 * y + 1 : h - 1;
            for (int x = 0; x < nw; x++) {
                int x0 = 2 * x < w ? 2 * x : w - 1, x1 = 2 * x + 1 < w ? 2 * x + 1 : w - 1;
                uint32_t q[4] = { src->texels[(size_t)y0 * w + x0], src->texels[(size_t)y0 * w + x1],
                                  src->texels[(size_t)y1 * w + x0], src->texels[(size_t)y1 * w + x1] };
                uint32_t out = 0;
                for (int sh = 0; sh < 32; sh += 8) {
                    uint32_t sum = 2;           /* rounding */
                    for (int k = 0; k < 4; k++)
                        sum += (q[k] >> sh) & 0xFF;
                    out |= (sum / 4) << sh;
                }
                l->texels[(size_t)y * nw + x] = out;
            }
        }
        w = nw;
        h = nh;
    }
    texture_check(t);
}

/* A level changed: if it is level 0 of a texture that generates its
   mipmaps, the others follow. */
static void level_changed(gl_context *c, GLenum target, GLint level)
{
    struct gl_texture *t = bound(c, target);
    if (t && level == 0 && t->generate_mipmap)
        generate_mipmaps(c, t);
}

static int pixel_args_ok(gl_context *c, GLenum format, GLenum type)
{
    int n = gl_format_components(format);
    if (!n || format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT ||
        format == GL_COLOR_INDEX || !gl_type_valid(type) || type == GL_BITMAP) {
        gl_error(c, GL_INVALID_ENUM);
        return 0;
    }
    return 1;
}

void GLAPIENTRY glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei width,
                             GLsizei height, GLint border, GLenum format, GLenum type,
                             const GLvoid *pixels)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(target), AI(level), AI(ifmt), AI(width), AI(height),
                                   AI(border), AE(format), AE(type) };
        if (gl_list_save_image(c, OP_TEX_IMAGE_2D, 8, a, pixels, width, height, format, type)) return;
    }
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_2D) { gl_error(c, GL_INVALID_ENUM); return; }
    if (!pixel_args_ok(c, format, type)) return;
    struct gl_texture *t = image_target(c, target, level, ifmt, width, height, border);
    if (!t) return;
    int w = width - 2 * border, h = height - 2 * border;
    struct gl_teximage *l = set_level(c, t, level, ifmt, w, h, border);
    upload(c, l, 0, 0, w, h, border, format, type, pixels);
    level_changed(c, target, level);
}

void GLAPIENTRY glTexImage1D(GLenum target, GLint level, GLint ifmt, GLsizei width,
                             GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(target), AI(level), AI(ifmt), AI(width), AI(border),
                                   AE(format), AE(type) };
        if (gl_list_save_image(c, OP_TEX_IMAGE_1D, 7, a, pixels, width, 1, format, type)) return;
    }
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_1D) { gl_error(c, GL_INVALID_ENUM); return; }
    if (!pixel_args_ok(c, format, type)) return;
    struct gl_texture *t = image_target(c, target, level, ifmt, width, 1 + 2 * border, border);
    if (!t) return;
    int w = width - 2 * border;
    struct gl_teximage *l = set_level(c, t, level, ifmt, w, 1, border);
    /* A 1D image is one row: skip the border pixels only. */
    if (pixels && l->texels) {
        struct gl_image_ref im;
        if (gl_image_setup(&im, pixels, width, 1, format, type, &c->unpack)) {
            GLenum base = base_format(ifmt);
            for (int x = 0; x < w; x++) {
                float rgba[4];
                gl_image_read(&im, x + border, 0, rgba);
                gl_pixel_transfer(c, rgba);
                l->texels[x] = to_texel(base, rgba);
            }
        }
    }
    level_changed(c, target, level);
}

static struct gl_teximage *sub_target(gl_context *c, GLenum target, GLint level,
                                      GLint x, GLint y, GLsizei w, GLsizei h)
{
    struct gl_texture *t = bound(c, target);
    if (!t) { gl_error(c, GL_INVALID_ENUM); return NULL; }
    if (level < 0 || level >= GL_MAX_TEXTURE_LEVELS) { gl_error(c, GL_INVALID_VALUE); return NULL; }
    struct gl_teximage *l = &t->level[level];
    if (!l->texels) { gl_error(c, GL_INVALID_OPERATION); return NULL; }
    if (w < 0 || h < 0 || x < 0 || y < 0 || x + w > l->width || y + h > l->height) {
        gl_error(c, GL_INVALID_VALUE);
        return NULL;
    }
    return l;
}

void GLAPIENTRY glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                                GLsizei width, GLsizei height, GLenum format, GLenum type,
                                const GLvoid *pixels)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(target), AI(level), AI(xoff), AI(yoff), AI(width),
                                   AI(height), AE(format), AE(type) };
        if (gl_list_save_image(c, OP_TEX_SUB_IMAGE_2D, 8, a, pixels, width, height, format, type)) return;
    }
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_2D) { gl_error(c, GL_INVALID_ENUM); return; }
    if (!pixel_args_ok(c, format, type)) return;
    struct gl_teximage *l = sub_target(c, target, level, xoff, yoff, width, height);
    if (l) {
        upload(c, l, xoff, yoff, width, height, 0, format, type, pixels);
        level_changed(c, target, level);
    }
}

void GLAPIENTRY glTexSubImage1D(GLenum target, GLint level, GLint xoff, GLsizei width,
                                GLenum format, GLenum type, const GLvoid *pixels)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(target), AI(level), AI(xoff), AI(width), AE(format), AE(type) };
        if (gl_list_save_image(c, OP_TEX_SUB_IMAGE_1D, 6, a, pixels, width, 1, format, type)) return;
    }
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_1D) { gl_error(c, GL_INVALID_ENUM); return; }
    if (!pixel_args_ok(c, format, type)) return;
    struct gl_teximage *l = sub_target(c, target, level, xoff, 0, width, 1);
    if (l) {
        upload(c, l, xoff, 0, width, 1, 0, format, type, pixels);
        level_changed(c, target, level);
    }
}

/* Copy a rectangle of the colour buffer into a level. */
static void copy_from_buffer(gl_context *c, struct gl_teximage *l, int x0, int y0,
                             int sx, int sy, int w, int h)
{
    GLenum base = base_format(l->internal_format);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int bx = sx + x, by = sy + y;
            float rgba[4] = { 0, 0, 0, 1 };
            if (bx >= 0 && by >= 0 && bx < c->width && by < c->height)
                gl_unpack_color(c->color[(size_t)by * c->width + bx], rgba);
            gl_pixel_transfer(c, rgba);
            l->texels[(size_t)(y0 + y) * l->width + x0 + x] = to_texel(base, rgba);
        }
}

void GLAPIENTRY glCopyTexImage2D(GLenum target, GLint level, GLenum ifmt, GLint x, GLint y,
                                 GLsizei width, GLsizei height, GLint border)
{
    GET_CONTEXT();
    LIST_SAVE(OP_COPY_TEX_IMAGE_2D, AE(target), AI(level), AE(ifmt), AI(x), AI(y), AI(width), AI(height), AI(border));
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_2D) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_texture *t = image_target(c, target, level, (GLint)ifmt, width, height, border);
    if (!t) return;
    int w = width - 2 * border, h = height - 2 * border;
    struct gl_teximage *l = set_level(c, t, level, (GLint)ifmt, w, h, border);
    if (l->texels)
        copy_from_buffer(c, l, 0, 0, x + border, y + border, w, h);
    level_changed(c, target, level);
}

void GLAPIENTRY glCopyTexImage1D(GLenum target, GLint level, GLenum ifmt, GLint x, GLint y,
                                 GLsizei width, GLint border)
{
    GET_CONTEXT();
    LIST_SAVE(OP_COPY_TEX_IMAGE_1D, AE(target), AI(level), AE(ifmt), AI(x), AI(y), AI(width), AI(border));
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_1D) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_texture *t = image_target(c, target, level, (GLint)ifmt, width, 1 + 2 * border, border);
    if (!t) return;
    int w = width - 2 * border;
    struct gl_teximage *l = set_level(c, t, level, (GLint)ifmt, w, 1, border);
    if (l->texels)
        copy_from_buffer(c, l, 0, 0, x + border, y, w, 1);
    level_changed(c, target, level);
}

void GLAPIENTRY glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                                    GLint x, GLint y, GLsizei width, GLsizei height)
{
    GET_CONTEXT();
    LIST_SAVE(OP_COPY_TEX_SUB_IMAGE_2D, AE(target), AI(level), AI(xoff), AI(yoff), AI(x), AI(y), AI(width), AI(height));
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_2D) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_teximage *l = sub_target(c, target, level, xoff, yoff, width, height);
    if (l) {
        copy_from_buffer(c, l, xoff, yoff, x, y, width, height);
        level_changed(c, target, level);
    }
}

void GLAPIENTRY glCopyTexSubImage1D(GLenum target, GLint level, GLint xoff, GLint x, GLint y,
                                    GLsizei width)
{
    GET_CONTEXT();
    LIST_SAVE(OP_COPY_TEX_SUB_IMAGE_1D, AE(target), AI(level), AI(xoff), AI(x), AI(y), AI(width));
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_1D) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_teximage *l = sub_target(c, target, level, xoff, 0, width, 1);
    if (l) {
        copy_from_buffer(c, l, xoff, 0, x, y, width, 1);
        level_changed(c, target, level);
    }
}

void GLAPIENTRY glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    struct gl_texture *t = bound(c, target);
    if (!t) { gl_error(c, GL_INVALID_ENUM); return; }
    if (level < 0 || level >= GL_MAX_TEXTURE_LEVELS) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!pixel_args_ok(c, format, type)) return;
    struct gl_teximage *l = &t->level[level];
    if (!l->texels)
        return;
    struct gl_image_ref im;
    if (!gl_image_setup(&im, pixels, l->width, l->height, format, type, &c->pack))
        return;
    GLenum base = base_format(l->internal_format);
    for (int y = 0; y < l->height; y++)
        for (int x = 0; x < l->width; x++) {
            float rgba[4];
            gl_unpack_color(l->texels[(size_t)y * l->width + x], rgba);
            /* A luminance texture reads back as L, not R + G + B. */
            if (base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA || base == GL_INTENSITY)
                rgba[1] = rgba[2] = 0;
            gl_image_write(&im, x, y, rgba);
        }
}

/* ---- parameters -------------------------------------------------------- */

static void tex_parameter(GLenum target, GLenum pname, const GLfloat *p)
{
    GET_CONTEXT();
    LIST_SAVE(OP_TEX_PARAMETER, AE(target), AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    OUTSIDE_BEGIN();
    struct gl_texture *t = bound(c, target);
    if (!t) { gl_error(c, GL_INVALID_ENUM); return; }
    GLenum e = (GLenum)p[0];
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR && e != GL_NEAREST_MIPMAP_NEAREST &&
            e != GL_LINEAR_MIPMAP_NEAREST && e != GL_NEAREST_MIPMAP_LINEAR &&
            e != GL_LINEAR_MIPMAP_LINEAR) { gl_error(c, GL_INVALID_ENUM); return; }
        t->min_filter = e;
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR) { gl_error(c, GL_INVALID_ENUM); return; }
        t->mag_filter = e;
        break;
    case GL_TEXTURE_WRAP_S:
    case GL_TEXTURE_WRAP_T:
        if (e != GL_REPEAT && e != GL_CLAMP && e != GL_CLAMP_TO_EDGE) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        if (pname == GL_TEXTURE_WRAP_S) t->wrap_s = e; else t->wrap_t = e;
        break;
    case GL_TEXTURE_BORDER_COLOR:
        for (int i = 0; i < 4; i++)
            t->border_color[i] = gl_clampf(p[i]);
        break;
    case GL_TEXTURE_PRIORITY:
        t->priority = gl_clampf(p[0]);
        break;
    case GL_GENERATE_MIPMAP_SGIS:
        t->generate_mipmap = p[0] != 0.0f;
        if (t->generate_mipmap)
            generate_mipmaps(c, t);     /* the levels follow level 0 now */
        break;
    default:
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    texture_check(t);
}

void GLAPIENTRY glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    GLfloat p[4] = { param, 0, 0, 0 };
    tex_parameter(target, pname, p);
}

void GLAPIENTRY glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    GLfloat p[4] = { (GLfloat)param, 0, 0, 0 };
    tex_parameter(target, pname, p);
}

void GLAPIENTRY glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params)
{
    GLfloat p[4] = { params[0], 0, 0, 0 };
    if (pname == GL_TEXTURE_BORDER_COLOR)
        memcpy(p, params, sizeof p);
    tex_parameter(target, pname, p);
}

void GLAPIENTRY glTexParameteriv(GLenum target, GLenum pname, const GLint *params)
{
    GLfloat p[4] = { (GLfloat)params[0], 0, 0, 0 };
    if (pname == GL_TEXTURE_BORDER_COLOR)       /* integers: the whole range is 0..1 */
        for (int i = 0; i < 4; i++)
            p[i] = (float)((2.0 * params[i] + 1.0) / 4294967295.0);
    tex_parameter(target, pname, p);
}

static int get_tex_parameter(gl_context *c, GLenum target, GLenum pname, float *out)
{
    struct gl_texture *t = bound(c, target);
    if (!t) { gl_error(c, GL_INVALID_ENUM); return 0; }
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: out[0] = (float)t->min_filter; return 1;
    case GL_TEXTURE_MAG_FILTER: out[0] = (float)t->mag_filter; return 1;
    case GL_TEXTURE_WRAP_S:     out[0] = (float)t->wrap_s; return 1;
    case GL_TEXTURE_WRAP_T:     out[0] = (float)t->wrap_t; return 1;
    case GL_TEXTURE_BORDER_COLOR: memcpy(out, t->border_color, 4 * sizeof(float)); return 4;
    case GL_TEXTURE_PRIORITY:   out[0] = t->priority; return 1;
    case GL_TEXTURE_RESIDENT:   out[0] = 1; return 1;
    case GL_GENERATE_MIPMAP_SGIS: out[0] = (float)t->generate_mipmap; return 1;
    }
    gl_error(c, GL_INVALID_ENUM);
    return 0;
}

void GLAPIENTRY glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_tex_parameter(c, target, pname, v);
    for (int i = 0; i < n; i++)
        params[i] = v[i];
}

void GLAPIENTRY glGetTexParameteriv(GLenum target, GLenum pname, GLint *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_tex_parameter(c, target, pname, v);
    for (int i = 0; i < n; i++)
        params[i] = pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_PRIORITY
                  ? (GLint)(((4294967295.0 * v[i]) - 1.0) / 2.0) : (GLint)v[i];
}

static int get_level_parameter(gl_context *c, GLenum target, GLint level, GLenum pname, float *out)
{
    struct gl_texture *t = bound(c, target);
    if (!t) {
        /* The proxy targets (GL_PROXY_TEXTURE_2D) are GL 1.1 too: "would
           this image fit?". Every legal size does here. */
        gl_error(c, GL_INVALID_ENUM);
        return 0;
    }
    if (level < 0 || level >= GL_MAX_TEXTURE_LEVELS) { gl_error(c, GL_INVALID_VALUE); return 0; }
    const struct gl_teximage *l = &t->level[level];
    GLenum base = l->texels ? base_format(l->internal_format) : 0;
    int bits8 = 8;
    switch (pname) {
    case GL_TEXTURE_WIDTH:  out[0] = l->texels ? (float)(l->width + 2 * l->border) : 0; return 1;
    case GL_TEXTURE_HEIGHT: out[0] = l->texels ? (float)(l->height + 2 * l->border) : 0; return 1;
    case GL_TEXTURE_BORDER: out[0] = (float)l->border; return 1;
    case GL_TEXTURE_INTERNAL_FORMAT: out[0] = l->texels ? (float)l->internal_format : 1; return 1;
    case GL_TEXTURE_RED_SIZE: case GL_TEXTURE_GREEN_SIZE: case GL_TEXTURE_BLUE_SIZE:
        out[0] = (base == GL_RGB || base == GL_RGBA) ? (float)bits8 : 0; return 1;
    case GL_TEXTURE_ALPHA_SIZE:
        out[0] = (base == GL_ALPHA || base == GL_LUMINANCE_ALPHA || base == GL_RGBA) ? (float)bits8 : 0;
        return 1;
    case GL_TEXTURE_LUMINANCE_SIZE:
        out[0] = (base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA) ? (float)bits8 : 0; return 1;
    case GL_TEXTURE_INTENSITY_SIZE:
        out[0] = base == GL_INTENSITY ? (float)bits8 : 0; return 1;
    }
    gl_error(c, GL_INVALID_ENUM);
    return 0;
}

void GLAPIENTRY glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[1];
    if (get_level_parameter(c, target, level, pname, v))
        params[0] = v[0];
}

void GLAPIENTRY glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[1];
    if (get_level_parameter(c, target, level, pname, v))
        params[0] = (GLint)v[0];
}

/* ---- the texture environment ------------------------------------------- */

static void tex_env(GLenum target, GLenum pname, const GLfloat *p)
{
    GET_CONTEXT();
    LIST_SAVE(OP_TEX_ENV, AE(target), AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_ENV) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_combine *cb = &TU(c)->combine;
    GLenum v = (GLenum)p[0];
    if (pname == GL_TEXTURE_ENV_MODE) {
        if (v != GL_MODULATE && v != GL_DECAL && v != GL_BLEND && v != GL_REPLACE &&
            v != GL_ADD && v != GL_COMBINE_EXT) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        TU(c)->env_mode = v;
        gl_update_combine(c);
    } else if (pname == GL_TEXTURE_ENV_COLOR) {
        for (int i = 0; i < 4; i++)
            TU(c)->env_color[i] = gl_clampf(p[i]);
    } else if (pname == GL_COMBINE_RGB_EXT || pname == GL_COMBINE_ALPHA_EXT) {
        if (v != GL_REPLACE && v != GL_MODULATE && v != GL_ADD &&
            v != GL_ADD_SIGNED_EXT && v != GL_INTERPOLATE_EXT) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        if (pname == GL_COMBINE_RGB_EXT) cb->func_rgb = v;
        else cb->func_alpha = v;
    } else if (pname >= GL_SOURCE0_RGB_EXT && pname <= GL_SOURCE2_ALPHA_EXT &&
               (pname & 7) < 3) {
        if (v != GL_TEXTURE && v != GL_CONSTANT_EXT && v != GL_PRIMARY_COLOR_EXT &&
            v != GL_PREVIOUS_EXT) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        if (pname < GL_SOURCE0_ALPHA_EXT) cb->source_rgb[pname - GL_SOURCE0_RGB_EXT] = v;
        else cb->source_alpha[pname - GL_SOURCE0_ALPHA_EXT] = v;
    } else if (pname >= GL_OPERAND0_RGB_EXT && pname <= GL_OPERAND2_RGB_EXT) {
        if (v != GL_SRC_COLOR && v != GL_ONE_MINUS_SRC_COLOR &&
            v != GL_SRC_ALPHA && v != GL_ONE_MINUS_SRC_ALPHA) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        cb->operand_rgb[pname - GL_OPERAND0_RGB_EXT] = v;
    } else if (pname >= GL_OPERAND0_ALPHA_EXT && pname <= GL_OPERAND2_ALPHA_EXT) {
        if (v != GL_SRC_ALPHA && v != GL_ONE_MINUS_SRC_ALPHA) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        cb->operand_alpha[pname - GL_OPERAND0_ALPHA_EXT] = v;
    } else if (pname == GL_RGB_SCALE_EXT || pname == GL_ALPHA_SCALE) {
        if (p[0] != 1.0f && p[0] != 2.0f && p[0] != 4.0f) {
            gl_error(c, GL_INVALID_VALUE);
            return;
        }
        if (pname == GL_RGB_SCALE_EXT) cb->scale_rgb = p[0];
        else cb->scale_alpha = p[0];
    } else {
        gl_error(c, GL_INVALID_ENUM);
    }
}

/* glGetTexEnv of anything but the colour: one value, or 0 (an error). */
static int get_tex_env(gl_context *c, GLenum pname, float *out)
{
    const struct gl_combine *cb = &TU(c)->combine;
    if (pname == GL_TEXTURE_ENV_MODE) *out = (float)TU(c)->env_mode;
    else if (pname == GL_COMBINE_RGB_EXT) *out = (float)cb->func_rgb;
    else if (pname == GL_COMBINE_ALPHA_EXT) *out = (float)cb->func_alpha;
    else if (pname >= GL_SOURCE0_RGB_EXT && pname <= GL_SOURCE2_RGB_EXT)
        *out = (float)cb->source_rgb[pname - GL_SOURCE0_RGB_EXT];
    else if (pname >= GL_SOURCE0_ALPHA_EXT && pname <= GL_SOURCE2_ALPHA_EXT)
        *out = (float)cb->source_alpha[pname - GL_SOURCE0_ALPHA_EXT];
    else if (pname >= GL_OPERAND0_RGB_EXT && pname <= GL_OPERAND2_RGB_EXT)
        *out = (float)cb->operand_rgb[pname - GL_OPERAND0_RGB_EXT];
    else if (pname >= GL_OPERAND0_ALPHA_EXT && pname <= GL_OPERAND2_ALPHA_EXT)
        *out = (float)cb->operand_alpha[pname - GL_OPERAND0_ALPHA_EXT];
    else if (pname == GL_RGB_SCALE_EXT) *out = cb->scale_rgb;
    else if (pname == GL_ALPHA_SCALE) *out = cb->scale_alpha;
    else { gl_error(c, GL_INVALID_ENUM); return 0; }
    return 1;
}

void GLAPIENTRY glTexEnvf(GLenum target, GLenum pname, GLfloat param)
{
    GLfloat p[4] = { param, 0, 0, 0 };
    tex_env(target, pname, p);
}

void GLAPIENTRY glTexEnvi(GLenum target, GLenum pname, GLint param)
{
    GLfloat p[4] = { (GLfloat)param, 0, 0, 0 };
    tex_env(target, pname, p);
}

void GLAPIENTRY glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params)
{
    GLfloat p[4] = { params[0], 0, 0, 0 };
    if (pname == GL_TEXTURE_ENV_COLOR)
        memcpy(p, params, sizeof p);
    tex_env(target, pname, p);
}

void GLAPIENTRY glTexEnviv(GLenum target, GLenum pname, const GLint *params)
{
    GLfloat p[4] = { (GLfloat)params[0], 0, 0, 0 };
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            p[i] = (float)((2.0 * params[i] + 1.0) / 4294967295.0);
    tex_env(target, pname, p);
}

void GLAPIENTRY glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_ENV) { gl_error(c, GL_INVALID_ENUM); return; }
    if (pname == GL_TEXTURE_ENV_COLOR) memcpy(params, TU(c)->env_color, 4 * sizeof(float));
    else get_tex_env(c, pname, params);
}

void GLAPIENTRY glGetTexEnviv(GLenum target, GLenum pname, GLint *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (target != GL_TEXTURE_ENV) { gl_error(c, GL_INVALID_ENUM); return; }
    float v;
    if (pname == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            params[i] = (GLint)(((4294967295.0 * TU(c)->env_color[i]) - 1.0) / 2.0);
    else if (get_tex_env(c, pname, &v))
        params[0] = (GLint)v;
}

/* ---- texture coordinate generation ------------------------------------- */

static void tex_gen(GLenum coord, GLenum pname, const GLfloat *p)
{
    GET_CONTEXT();
    LIST_SAVE(OP_TEX_GEN, AE(coord), AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    OUTSIDE_BEGIN();
    if (coord < GL_S || coord > GL_Q) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_texgen *g = &TU(c)->texgen[coord - GL_S];
    switch (pname) {
    case GL_TEXTURE_GEN_MODE: {
        GLenum m = (GLenum)p[0];
        if (m != GL_OBJECT_LINEAR && m != GL_EYE_LINEAR && m != GL_SPHERE_MAP) {
            gl_error(c, GL_INVALID_ENUM);
            return;
        }
        if (m == GL_SPHERE_MAP && (coord == GL_R || coord == GL_Q)) {
            gl_error(c, GL_INVALID_ENUM);   /* a sphere map makes s and t only */
            return;
        }
        g->mode = m;
        break;
    }
    case GL_OBJECT_PLANE:
        memcpy(g->object_plane, p, 4 * sizeof(float));
        break;
    case GL_EYE_PLANE: {
        /* Kept in eye coordinates: the plane times the inverse of the
           modelview matrix in force now (the spec). */
        const float *mi = gl_modelview_inverse(c);
        for (int j = 0; j < 4; j++)
            g->eye_plane[j] = p[0] * mi[j * 4 + 0] + p[1] * mi[j * 4 + 1] +
                              p[2] * mi[j * 4 + 2] + p[3] * mi[j * 4 + 3];
        break;
    }
    default:
        gl_error(c, GL_INVALID_ENUM);
    }
}

void GLAPIENTRY glTexGenf(GLenum coord, GLenum pname, GLfloat param)
{
    if (pname != GL_TEXTURE_GEN_MODE) { GET_CONTEXT(); gl_error(c, GL_INVALID_ENUM); return; }
    GLfloat p[4] = { param, 0, 0, 0 };
    tex_gen(coord, pname, p);
}

void GLAPIENTRY glTexGeni(GLenum coord, GLenum pname, GLint param) { glTexGenf(coord, pname, (GLfloat)param); }
void GLAPIENTRY glTexGend(GLenum coord, GLenum pname, GLdouble param) { glTexGenf(coord, pname, (GLfloat)param); }

void GLAPIENTRY glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params)
{
    GLfloat p[4] = { params[0], 0, 0, 0 };
    if (pname != GL_TEXTURE_GEN_MODE)
        memcpy(p, params, sizeof p);
    tex_gen(coord, pname, p);
}

void GLAPIENTRY glTexGeniv(GLenum coord, GLenum pname, const GLint *params)
{
    GLfloat p[4] = { (GLfloat)params[0], 0, 0, 0 };
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int i = 0; i < 4; i++) p[i] = (GLfloat)params[i];
    tex_gen(coord, pname, p);
}

void GLAPIENTRY glTexGendv(GLenum coord, GLenum pname, const GLdouble *params)
{
    GLfloat p[4] = { (GLfloat)params[0], 0, 0, 0 };
    if (pname != GL_TEXTURE_GEN_MODE)
        for (int i = 0; i < 4; i++) p[i] = (GLfloat)params[i];
    tex_gen(coord, pname, p);
}

static int get_tex_gen(gl_context *c, GLenum coord, GLenum pname, float *out)
{
    if (coord < GL_S || coord > GL_Q) { gl_error(c, GL_INVALID_ENUM); return 0; }
    struct gl_texgen *g = &TU(c)->texgen[coord - GL_S];
    switch (pname) {
    case GL_TEXTURE_GEN_MODE: out[0] = (float)g->mode; return 1;
    case GL_OBJECT_PLANE: memcpy(out, g->object_plane, 4 * sizeof(float)); return 4;
    case GL_EYE_PLANE: memcpy(out, g->eye_plane, 4 * sizeof(float)); return 4;
    }
    gl_error(c, GL_INVALID_ENUM);
    return 0;
}

void GLAPIENTRY glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_tex_gen(c, coord, pname, v);
    for (int i = 0; i < n; i++) params[i] = v[i];
}

void GLAPIENTRY glGetTexGeniv(GLenum coord, GLenum pname, GLint *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_tex_gen(c, coord, pname, v);
    for (int i = 0; i < n; i++) params[i] = (GLint)v[i];
}

void GLAPIENTRY glGetTexGendv(GLenum coord, GLenum pname, GLdouble *params)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_tex_gen(c, coord, pname, v);
    for (int i = 0; i < n; i++) params[i] = v[i];
}

void gl_texgen(gl_context *c, int unit, const float obj[4], const float eye[4],
               const float n[3], float tex[4])
{
    float sphere[2] = { 0, 0 };
    int have_sphere = 0;
    for (int i = 0; i < 4; i++) {
        const struct gl_texgen *g = &c->unit[unit].texgen[i];
        if (!g->on)
            continue;
        const float *p;
        switch (g->mode) {
        case GL_OBJECT_LINEAR:
            p = g->object_plane;
            tex[i] = p[0] * obj[0] + p[1] * obj[1] + p[2] * obj[2] + p[3] * obj[3];
            break;
        case GL_EYE_LINEAR:
            p = g->eye_plane;
            tex[i] = p[0] * eye[0] + p[1] * eye[1] + p[2] * eye[2] + p[3] * eye[3];
            break;
        default:            /* GL_SPHERE_MAP, s and t only */
            if (!have_sphere) {
                /* u: from the eye to the vertex; r: u reflected about the
                   normal; m: where r points on the sphere's image. */
                float u[3] = { eye[0], eye[1], eye[2] };
                float len = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
                if (len > 0.0f) { u[0] /= len; u[1] /= len; u[2] /= len; }
                float d = n[0] * u[0] + n[1] * u[1] + n[2] * u[2];
                float r[3] = { u[0] - 2 * n[0] * d, u[1] - 2 * n[1] * d, u[2] - 2 * n[2] * d };
                float m = 2.0f * sqrtf(r[0] * r[0] + r[1] * r[1] + (r[2] + 1) * (r[2] + 1));
                if (m == 0.0f) m = 1.0f;
                sphere[0] = r[0] / m + 0.5f;
                sphere[1] = r[1] / m + 0.5f;
                have_sphere = 1;
            }
            tex[i] = sphere[i];
            break;
        }
    }
}

/* ---- sampling ---------------------------------------------------------- */

struct gl_texture *gl_unit_texture(gl_context *c, int u)
{
    const struct gl_texunit *tu = &c->unit[u];
    struct gl_texture *t = tu->tex2d_on ? tu->bound_2d : tu->tex1d_on ? tu->bound_1d : NULL;
    return t && t->complete ? t : NULL;
}

int gl_units_used(gl_context *c)
{
    for (int u = LGL_MAX_TEXTURE_UNITS - 1; u > 0; u--)
        if (gl_unit_texture(c, u))
            return u + 1;
    return 1;
}

void gl_update_combine(gl_context *c)
{
    c->combine_units = 0;
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++)
        if (c->unit[u].env_mode == GL_COMBINE_EXT)
            c->combine_units |= 1u << u;
}

int gl_attr_count(gl_context *c)
{
    return A_TEX(gl_units_used(c));
}

/* A texel index along an axis of n texels, for the wrap mode; -1: outside
   (the border colour, GL_CLAMP only). */
static int wrap(int i, int n, GLenum mode)
{
    if (mode == GL_REPEAT) {
        i %= n;
        return i < 0 ? i + n : i;
    }
    if (mode == GL_CLAMP_TO_EDGE)
        return i < 0 ? 0 : i >= n ? n - 1 : i;
    return i < 0 || i >= n ? -1 : i;
}

static void texel(const struct gl_texture *t, const struct gl_teximage *l, int i, int j, float *out)
{
    if (i < 0 || j < 0) {
        memcpy(out, t->border_color, 4 * sizeof(float));
        return;
    }
    gl_unpack_color(l->texels[(size_t)j * l->width + i], out);
}

/* One level, nearest or linear. */
static void sample_level(const struct gl_texture *t, int level, float s, float tt, int linear, float *out)
{
    const struct gl_teximage *l = &t->level[level];
    int w = l->width, h = l->height;
    if (t->wrap_s == GL_CLAMP) s = gl_clampf(s);
    if (t->wrap_t == GL_CLAMP) tt = gl_clampf(tt);
    float u = s * (float)w, v = tt * (float)h;
    if (!linear) {
        int i = (int)floorf(u), j = (int)floorf(v);
        /* GL_CLAMP with s = 1 lands just past the last texel: keep it in. */
        if (t->wrap_s == GL_CLAMP && i >= w) i = w - 1;
        if (t->wrap_t == GL_CLAMP && j >= h) j = h - 1;
        texel(t, l, wrap(i, w, t->wrap_s), h == 1 ? 0 : wrap(j, h, t->wrap_t), out);
        return;
    }
    u -= 0.5f;
    v -= 0.5f;
    int i0 = (int)floorf(u), j0 = (int)floorf(v);
    float a = u - (float)i0, b = v - (float)j0;
    int ia = wrap(i0, w, t->wrap_s), ib = wrap(i0 + 1, w, t->wrap_s);
    int ja, jb;
    if (h == 1) {               /* a 1D texture: one row */
        ja = jb = 0;
        b = 0.0f;
    } else {
        ja = wrap(j0, h, t->wrap_t);
        jb = wrap(j0 + 1, h, t->wrap_t);
    }
    float t00[4], t10[4], t01[4], t11[4];
    texel(t, l, ia, ja, t00);
    texel(t, l, ib, ja, t10);
    texel(t, l, ia, jb, t01);
    texel(t, l, ib, jb, t11);
    for (int k = 0; k < 4; k++)
        out[k] = (1 - a) * (1 - b) * t00[k] + a * (1 - b) * t10[k] +
                 (1 - a) * b * t01[k] + a * b * t11[k];
}

static int max_level(const struct gl_texture *t)
{
    int w = t->level[0].width, h = t->level[0].height, n = 0;
    while (w > 1 || h > 1) {
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        n++;
    }
    return n;
}

static void sample(const struct gl_texture *t, float s, float tt, const struct gl_frag_info *fi,
                   int u, float *out)
{
    const struct gl_teximage *l0 = &t->level[0];
    float lambda = -1.0f;
    if (fi) {
        float w = (float)l0->width, h = (float)l0->height;
        float ux = fi->dsdx[u] * w, vx = fi->dtdx[u] * h, uy = fi->dsdy[u] * w, vy = fi->dtdy[u] * h;
        float rho2 = fmaxf(ux * ux + vx * vx, uy * uy + vy * vy);
        if (rho2 > 0.0f)
            lambda = 0.5f * log2f(rho2);
    }
    GLenum min = t->min_filter;
    /* The switch-over point: 0.5 when magnifying linearly but minifying
       with GL_*_MIPMAP_NEAREST, else 0 (so the two meet without a step). */
    float cpt = (t->mag_filter == GL_LINEAR &&
                 (min == GL_NEAREST_MIPMAP_NEAREST || min == GL_LINEAR_MIPMAP_NEAREST)) ? 0.5f : 0.0f;
    if (lambda <= cpt) {
        sample_level(t, 0, s, tt, t->mag_filter == GL_LINEAR, out);
        return;
    }
    switch (min) {
    case GL_NEAREST: sample_level(t, 0, s, tt, 0, out); return;
    case GL_LINEAR:  sample_level(t, 0, s, tt, 1, out); return;
    }
    int top = max_level(t);
    int linear = min == GL_LINEAR_MIPMAP_NEAREST || min == GL_LINEAR_MIPMAP_LINEAR;
    if (min == GL_NEAREST_MIPMAP_NEAREST || min == GL_LINEAR_MIPMAP_NEAREST) {
        int d = lambda <= 0.5f ? 0 : (int)ceilf(lambda + 0.5f) - 1;
        if (d > top) d = top;
        sample_level(t, d, s, tt, linear, out);
        return;
    }
    if (lambda >= (float)top) {
        sample_level(t, top, s, tt, linear, out);
        return;
    }
    int d1 = (int)floorf(lambda);
    float f = lambda - (float)d1;
    float a[4], b[4];
    sample_level(t, d1, s, tt, linear, a);
    sample_level(t, d1 + 1, s, tt, linear, b);
    for (int k = 0; k < 4; k++)
        out[k] = (1 - f) * a[k] + f * b[k];
}

/* ---- GL_EXT_texture_env_combine ------------------------------------------ */

/* One channel of a combine function: its arguments a0, a1, a2 (each
   already its source taken as its operand, 0..1), the function, and the
   scale (1, 2 or 4). The result is clamped to 0..1.

     GL_REPLACE          a0
     GL_MODULATE         a0 * a1
     GL_ADD              a0 + a1
     GL_ADD_SIGNED_EXT   a0 + a1 - 0.5
     GL_INTERPOLATE_EXT  a0 * a2 + a1 * (1 - a2) */
static float combine_value(GLenum func, float a0, float a1, float a2, float scale)
{
    float r = 0.f;
    switch (func)
    {
        case GL_MODULATE:
            r = a0 *a1;
            break;

        case GL_ADD:
            r = a0 + a1;
            break;

        case GL_ADD_SIGNED_EXT:
            r = a0 + a1 - 0.5f;
            break;

        case GL_INTERPOLATE_EXT:
            r = a0 * a2 + a1 * (1.f - a2);
            break;

        case GL_REPLACE:
        default:
            r = a0;
            break;
    }

    r *= scale;
    r = (r < 0.f ? 0.f : (r > 1.f ? 1.f : r));

    return r;
}

/* What source src gives: tx the unit's texel, cc its constant colour,
   primary the fragment's colour before the units, prev the colour the
   unit before made. */
static const float *combine_source(GLenum src, const float *tx, const float *cc,
                                   const float *primary, const float *prev)
{
    switch (src) {
    case GL_TEXTURE:           return tx;
    case GL_CONSTANT_EXT:      return cc;
    case GL_PRIMARY_COLOR_EXT: return primary;
    default:                   return prev;     /* GL_PREVIOUS_EXT */
    }
}

/* The GL_COMBINE_EXT environment: the colour in cf from the arguments its
   sources and operands give, RGB and alpha each with its own function.
   Never inlined: in gl_texture_fragment it slowed the classic modes too. */
__attribute__((noinline))
static void combine(const struct gl_combine *cb, const float *tx, const float *cc,
                    const float *primary, float *cf)
{
    float prev[4], rgb[3][3], alpha[3];
    memcpy(prev, cf, sizeof prev);
    for (int i = 0; i < 3; i++) {
        const float *s = combine_source(cb->source_rgb[i], tx, cc, primary, prev);
        for (int k = 0; k < 3; k++) {
            switch (cb->operand_rgb[i]) {
            case GL_SRC_COLOR:           rgb[i][k] = s[k]; break;
            case GL_ONE_MINUS_SRC_COLOR: rgb[i][k] = 1 - s[k]; break;
            case GL_SRC_ALPHA:           rgb[i][k] = s[3]; break;
            default:                     rgb[i][k] = 1 - s[3]; break;
            }
        }
        s = combine_source(cb->source_alpha[i], tx, cc, primary, prev);
        alpha[i] = cb->operand_alpha[i] == GL_SRC_ALPHA ? s[3] : 1 - s[3];
    }
    for (int k = 0; k < 3; k++)
        cf[k] = combine_value(cb->func_rgb, rgb[0][k], rgb[1][k], rgb[2][k], cb->scale_rgb);
    cf[3] = combine_value(cb->func_alpha, alpha[0], alpha[1], alpha[2], cb->scale_alpha);
}

void gl_texture_fragment(gl_context *c, int u, struct gl_texture *t, float *attr,
                         const float primary[4], const struct gl_frag_info *fi)
{
    const float *tc = &attr[A_TEX(u)];
    float s = tc[0], tt = tc[1], q = tc[3];
    if (q != 1.0f && q != 0.0f) {
        s /= q;
        tt /= q;
    }
    float tx[4];
    sample(t, s, tt, fi, u, tx);

    /* The environment (GL 1.1 table 3.11). Lt and It are in red. Cf, the
       colour coming in, is what the unit before made of it. */
    float *cf = &attr[A_R];
    const float *cc = c->unit[u].env_color;
    GLenum base = t->base_format, mode = c->unit[u].env_mode;
    if (mode == GL_COMBINE_EXT) {
        combine(&c->unit[u].combine, tx, cc, primary, cf);
        return;
    }
    if (mode == GL_ADD) {               /* GL_EXT_texture_env_add */
        for (int k = 0; k < 3 && base != GL_ALPHA; k++) {
            float sum = cf[k] + (base == GL_RGB || base == GL_RGBA ? tx[k] : tx[0]);
            cf[k] = sum > 1 ? 1 : sum;
        }
        if (base == GL_INTENSITY)
            cf[3] = cf[3] + tx[0] > 1 ? 1 : cf[3] + tx[0];
        else if (base == GL_ALPHA || base == GL_LUMINANCE_ALPHA || base == GL_RGBA)
            cf[3] *= tx[3];
        return;
    }
    switch (base) {
    case GL_ALPHA:
        cf[3] = mode == GL_REPLACE ? tx[3] : mode == GL_DECAL ? cf[3] : cf[3] * tx[3];
        break;
    case GL_LUMINANCE:
    case GL_LUMINANCE_ALPHA: {
        float L = tx[0];
        for (int k = 0; k < 3; k++)
            cf[k] = mode == GL_REPLACE ? L : mode == GL_MODULATE ? cf[k] * L :
                    mode == GL_BLEND ? cf[k] * (1 - L) + cc[k] * L : cf[k];
        if (base == GL_LUMINANCE_ALPHA && mode != GL_DECAL)
            cf[3] = mode == GL_REPLACE ? tx[3] : cf[3] * tx[3];
        break;
    }
    case GL_INTENSITY: {
        float I = tx[0];
        for (int k = 0; k < 4; k++)
            cf[k] = mode == GL_REPLACE ? I : mode == GL_MODULATE ? cf[k] * I :
                    mode == GL_BLEND ? cf[k] * (1 - I) + cc[k] * I : cf[k];
        break;
    }
    case GL_RGB:
        for (int k = 0; k < 3; k++)
            cf[k] = mode == GL_MODULATE ? cf[k] * tx[k] :
                    mode == GL_BLEND ? cf[k] * (1 - tx[k]) + cc[k] * tx[k] : tx[k];
        break;
    default:            /* GL_RGBA */
        for (int k = 0; k < 3; k++)
            cf[k] = mode == GL_MODULATE ? cf[k] * tx[k] :
                    mode == GL_BLEND ? cf[k] * (1 - tx[k]) + cc[k] * tx[k] :
                    mode == GL_DECAL ? cf[k] * (1 - tx[3]) + tx[k] * tx[3] : tx[k];
        if (mode == GL_REPLACE) cf[3] = tx[3];
        else if (mode != GL_DECAL) cf[3] = cf[3] * tx[3];
        break;
    }
}
