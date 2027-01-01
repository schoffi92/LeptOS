/*
 * gluScaleImage and the mipmap builders (gluBuild1DMipmaps,
 * gluBuild2DMipmaps, gluBuild1DMipmapLevels, gluBuild2DMipmapLevels).
 *
 * An image is read from client memory as GL's unpack state lays it out
 * (glPixelStore, read back with glGetIntegerv), into floats, one per
 * component; the format only says how many components a pixel has, so
 * every format is treated alike. Scaling averages the source area under
 * each destination pixel, weighted by how much of each source pixel it
 * covers: halving is the plain 2 x 2 box filter, magnifying repeats
 * pixels. The mipmap builders scale the image to powers of two first (as
 * GL 1.1 needs), then halve it level by level down to 1 x 1, and give
 * each level to glTexImage as floats.
 */
#include <GL/glu.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int components(GLenum format)
{
    switch (format) {
    case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE:
        return 1;
    case GL_LUMINANCE_ALPHA:
        return 2;
    case GL_RGB: case GL_BGR:
        return 3;
    case GL_RGBA: case GL_BGRA:
        return 4;
    }
    return 0;
}

static int type_size(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    }
    return 0;
}

/* glPixelStore's state for one direction. */
struct store {
    GLint row_length, skip_rows, skip_pixels, alignment, swap;
};

static void get_store(struct store *s, int pack)
{
    glGetIntegerv(pack ? GL_PACK_ROW_LENGTH : GL_UNPACK_ROW_LENGTH, &s->row_length);
    glGetIntegerv(pack ? GL_PACK_SKIP_ROWS : GL_UNPACK_SKIP_ROWS, &s->skip_rows);
    glGetIntegerv(pack ? GL_PACK_SKIP_PIXELS : GL_UNPACK_SKIP_PIXELS, &s->skip_pixels);
    glGetIntegerv(pack ? GL_PACK_ALIGNMENT : GL_UNPACK_ALIGNMENT, &s->alignment);
    GLboolean b = GL_FALSE;
    glGetBooleanv(pack ? GL_PACK_SWAP_BYTES : GL_UNPACK_SWAP_BYTES, &b);
    s->swap = b;
    if (s->alignment < 1)
        s->alignment = 1;
}

/* Where component k of pixel (x, y) is. */
static size_t offset(const struct store *s, int width, int comps, int size, int x, int y, int k)
{
    size_t len = s->row_length > 0 ? (size_t)s->row_length : (size_t)width;
    size_t bytes = (size_t)size * comps * len, a = (size_t)s->alignment;
    size_t row = (size_t)size >= a ? bytes : (bytes + a - 1) / a * a;
    return (size_t)(y + s->skip_rows) * row +
           ((size_t)(x + s->skip_pixels) * comps + k) * size;
}

static void swap_bytes(uint8_t *b, int n)
{
    for (int i = 0; i < n / 2; i++) {
        uint8_t t = b[i];
        b[i] = b[n - 1 - i];
        b[n - 1 - i] = t;
    }
}

/* Integers are normalized: unsigned to 0..1, signed to -1..1. */
static float read_elem(const uint8_t *p, GLenum type, int swap)
{
    uint8_t b[4];
    int n = type_size(type);
    memcpy(b, p, n);
    if (swap && n > 1)
        swap_bytes(b, n);
    switch (type) {
    case GL_UNSIGNED_BYTE:  return b[0] / 255.0f;
    case GL_BYTE:           return (int8_t)b[0] / 127.0f;
    case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, b, 2); return v / 65535.0f; }
    case GL_SHORT:          { int16_t v; memcpy(&v, b, 2); return v / 32767.0f; }
    case GL_UNSIGNED_INT:   { uint32_t v; memcpy(&v, b, 4); return (float)(v / 4294967295.0); }
    case GL_INT:            { int32_t v; memcpy(&v, b, 4); return (float)(v / 2147483647.0); }
    default:                { float v; memcpy(&v, b, 4); return v; }
    }
}

static float clamp(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void write_elem(uint8_t *p, GLenum type, int swap, float f)
{
    uint8_t b[4];
    int n = type_size(type);
    switch (type) {
    case GL_UNSIGNED_BYTE:  b[0] = (uint8_t)lrintf(clamp(f, 0, 1) * 255.0f); break;
    case GL_BYTE:           b[0] = (uint8_t)(int8_t)lrintf(clamp(f, -1, 1) * 127.0f); break;
    case GL_UNSIGNED_SHORT: { uint16_t v = (uint16_t)lrintf(clamp(f, 0, 1) * 65535.0f); memcpy(b, &v, 2); break; }
    case GL_SHORT:          { int16_t v = (int16_t)lrintf(clamp(f, -1, 1) * 32767.0f); memcpy(b, &v, 2); break; }
    case GL_UNSIGNED_INT:   { uint32_t v = (uint32_t)llrint(clamp(f, 0, 1) * 4294967295.0); memcpy(b, &v, 4); break; }
    case GL_INT:            { int32_t v = (int32_t)llrint(clamp(f, -1, 1) * 2147483647.0); memcpy(b, &v, 4); break; }
    default:                memcpy(b, &f, 4); break;
    }
    if (swap && n > 1)
        swap_bytes(b, n);
    memcpy(p, b, n);
}

/* The image in client memory as floats (malloc'd), unpacked. */
static float *unpack_image(int w, int h, int comps, GLenum type, const void *data)
{
    struct store s;
    get_store(&s, 0);
    float *out = malloc((size_t)w * h * comps * sizeof *out);
    if (!out)
        return NULL;
    int size = type_size(type);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int k = 0; k < comps; k++)
                out[((size_t)y * w + x) * comps + k] =
                    read_elem((const uint8_t *)data + offset(&s, w, comps, size, x, y, k), type, s.swap);
    return out;
}

/* Resample in (win x hin) to out (wout x hout): each output pixel is the
   average of the input area it covers. */
static void scale(int comps, int win, int hin, const float *in, int wout, int hout, float *out)
{
    double sx = (double)win / wout, sy = (double)hin / hout;
    for (int oy = 0; oy < hout; oy++) {
        double y0 = oy * sy, y1 = y0 + sy;
        for (int ox = 0; ox < wout; ox++) {
            double x0 = ox * sx, x1 = x0 + sx;
            double acc[4] = { 0, 0, 0, 0 }, area = 0;
            for (int iy = (int)y0; iy < hin && iy < y1; iy++) {
                double wy = fmin(y1, iy + 1.0) - fmax(y0, (double)iy);
                if (wy <= 0)
                    continue;
                for (int ix = (int)x0; ix < win && ix < x1; ix++) {
                    double wx = fmin(x1, ix + 1.0) - fmax(x0, (double)ix);
                    if (wx <= 0)
                        continue;
                    const float *p = &in[((size_t)iy * win + ix) * comps];
                    for (int k = 0; k < comps; k++)
                        acc[k] += wx * wy * p[k];
                    area += wx * wy;
                }
            }
            float *q = &out[((size_t)oy * wout + ox) * comps];
            for (int k = 0; k < comps; k++)
                q[k] = area > 0 ? (float)(acc[k] / area) : 0.0f;
        }
    }
}

GLint GLAPIENTRY gluScaleImage(GLenum format, GLsizei wIn, GLsizei hIn, GLenum typeIn,
                               const void *dataIn, GLsizei wOut, GLsizei hOut, GLenum typeOut,
                               GLvoid *dataOut)
{
    int comps = components(format);
    if (!comps || !type_size(typeIn) || !type_size(typeOut))
        return GLU_INVALID_ENUM;
    if (wIn < 0 || hIn < 0 || wOut < 0 || hOut < 0)
        return GLU_INVALID_VALUE;
    if (!wIn || !hIn || !wOut || !hOut)
        return 0;
    float *in = unpack_image(wIn, hIn, comps, typeIn, dataIn);
    float *out = malloc((size_t)wOut * hOut * comps * sizeof *out);
    if (!in || !out) {
        free(in);
        free(out);
        return GLU_OUT_OF_MEMORY;
    }
    scale(comps, wIn, hIn, in, wOut, hOut, out);
    struct store s;
    get_store(&s, 1);
    int size = type_size(typeOut);
    for (int y = 0; y < hOut; y++)
        for (int x = 0; x < wOut; x++)
            for (int k = 0; k < comps; k++)
                write_elem((uint8_t *)dataOut + offset(&s, wOut, comps, size, x, y, k), typeOut,
                           s.swap, out[((size_t)y * wOut + x) * comps + k]);
    free(in);
    free(out);
    return 0;
}

/* ---- mipmaps ----------------------------------------------------------- */

static int log2i(int n)
{
    int l = 0;
    while (n > 1) {
        n >>= 1;
        l++;
    }
    return l;
}

/* The largest power of two <= n, and <= GL's texture size limit. */
static int fit(int n)
{
    GLint max = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max);
    int p = 1;
    while (p * 2 <= n && (max <= 0 || p * 2 <= max))
        p *= 2;
    return p;
}

static void upload(GLenum target, int one_d, int level, GLint ifmt, int w, int h,
                   GLenum format, const float *px)
{
    if (one_d)
        glTexImage1D(target, level, ifmt, w, 0, format, GL_FLOAT, px);
    else
        glTexImage2D(target, level, ifmt, w, h, 0, format, GL_FLOAT, px);
}

/* Levels userLevel, userLevel + 1, ... from img (w x h, the image of
   userLevel), each halved from the one before; the ones from base to max
   go to GL. img is consumed. */
static GLint build_levels(GLenum target, int one_d, GLint ifmt, int w, int h, GLenum format,
                          int comps, int user_level, int base, int max, float *img)
{
    /* Our floats, tightly packed: GL's unpack state must not apply. */
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
    GLint result = 0;
    for (int level = user_level; level <= max; level++) {
        if (level >= base)
            upload(target, one_d, level, ifmt, w, h, format, img);
        if (w == 1 && h == 1)
            break;
        int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        float *next = malloc((size_t)nw * nh * comps * sizeof *next);
        if (!next) {
            result = GLU_OUT_OF_MEMORY;
            break;
        }
        scale(comps, w, h, img, nw, nh, next);
        free(img);
        img = next;
        w = nw;
        h = nh;
    }
    free(img);
    glPopClientAttrib();
    return result;
}

static GLint check_args(int w, int h, GLenum format, GLenum type)
{
    if (w < 1 || h < 1)
        return GLU_INVALID_VALUE;
    if (!components(format) || !type_size(type))
        return GLU_INVALID_ENUM;
    return 0;
}

static GLint build(GLenum target, int one_d, GLint ifmt, int w, int h, GLenum format,
                   GLenum type, const void *data)
{
    GLint e = check_args(w, h, format, type);
    if (e)
        return e;
    int comps = components(format);
    float *img = unpack_image(w, h, comps, type, data);
    if (!img)
        return GLU_OUT_OF_MEMORY;
    int nw = fit(w), nh = one_d ? 1 : fit(h);
    if (nw != w || nh != h) {
        float *s = malloc((size_t)nw * nh * comps * sizeof *s);
        if (!s) {
            free(img);
            return GLU_OUT_OF_MEMORY;
        }
        scale(comps, w, h, img, nw, nh, s);
        free(img);
        img = s;
    }
    int top = log2i(nw > nh ? nw : nh);
    return build_levels(target, one_d, ifmt, nw, nh, format, comps, 0, 0, top, img);
}

static GLint build_with_levels(GLenum target, int one_d, GLint ifmt, int w, int h,
                               GLenum format, GLenum type, GLint level, GLint base, GLint max,
                               const void *data)
{
    GLint e = check_args(w, h, format, type);
    if (e)
        return e;
    int last = level + log2i(w > h ? w : h);
    if (level < 0 || base < level || max < base || max > last)
        return GLU_INVALID_VALUE;
    float *img = unpack_image(w, h, components(format), type, data);
    if (!img)
        return GLU_OUT_OF_MEMORY;
    return build_levels(target, one_d, ifmt, w, h, format, components(format), level, base, max, img);
}

GLint GLAPIENTRY gluBuild1DMipmaps(GLenum target, GLint internalFormat, GLsizei width,
                                   GLenum format, GLenum type, const void *data)
{
    return build(target, 1, internalFormat, width, 1, format, type, data);
}

GLint GLAPIENTRY gluBuild2DMipmaps(GLenum target, GLint internalFormat, GLsizei width,
                                   GLsizei height, GLenum format, GLenum type, const void *data)
{
    return build(target, 0, internalFormat, width, height, format, type, data);
}

GLint GLAPIENTRY gluBuild1DMipmapLevels(GLenum target, GLint internalFormat, GLsizei width,
                                        GLenum format, GLenum type, GLint level, GLint base,
                                        GLint max, const void *data)
{
    return build_with_levels(target, 1, internalFormat, width, 1, format, type, level, base, max, data);
}

GLint GLAPIENTRY gluBuild2DMipmapLevels(GLenum target, GLint internalFormat, GLsizei width,
                                        GLsizei height, GLenum format, GLenum type, GLint level,
                                        GLint base, GLint max, const void *data)
{
    return build_with_levels(target, 0, internalFormat, width, height, format, type, level, base,
                             max, data);
}
