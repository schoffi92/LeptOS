/*
 * Pixel rectangles in the program's memory: glTexImage, glDrawPixels,
 * glReadPixels, glBitmap, glGetTexImage.
 *
 * A rectangle is described by a format (which components: GL_RGB,
 * GL_LUMINANCE, GL_DEPTH_COMPONENT, ...), a type (how each is stored:
 * GL_UNSIGNED_BYTE, GL_FLOAT, ... or GL_BITMAP, one bit per value) and the
 * pixel store state (glPixelStore): rows may be longer than the image
 * (GL_*_ROW_LENGTH), start after skipped rows and pixels, and each row
 * starts on a multiple of GL_*_ALIGNMENT bytes (4 by default: a 3-pixel
 * GL_RGB row of bytes takes 12 bytes, not 9). The first row in memory is
 * the bottom of the image.
 *
 * Colour and depth values are normalized as colours are (unsigned
 * c / (2^b - 1), signed (2c + 1) / (2^b - 1)); stencil and colour-index
 * values stay integers.
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

int gl_format_components(GLenum format)
{
    switch (format) {
    case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE:
    case GL_COLOR_INDEX: case GL_STENCIL_INDEX: case GL_DEPTH_COMPONENT:
        return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: case GL_BGR: return 3;
    case GL_RGBA: case GL_BGRA: return 4;
    }
    return 0;
}

static int type_bytes(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    case GL_BITMAP: return 0;
    }
    return -1;
}

int gl_type_valid(GLenum type)
{
    return type_bytes(type) >= 0;
}

static int is_integer_format(GLenum format)
{
    return format == GL_STENCIL_INDEX || format == GL_COLOR_INDEX;
}

int gl_image_setup(struct gl_image_ref *im, const void *data, int width, int height,
                   GLenum format, GLenum type, const struct gl_pixelstore *store)
{
    im->comps = gl_format_components(format);
    im->elem_size = type_bytes(type);
    if (!im->comps || im->elem_size < 0)
        return 0;
    if (type == GL_BITMAP && !is_integer_format(format))
        return 0;
    im->base = data;
    im->width = width;
    im->height = height;
    im->format = format;
    im->type = type;
    im->store = store;

    size_t len = store->row_length > 0 ? (size_t)store->row_length : (size_t)width;
    size_t a = store->alignment ? (size_t)store->alignment : 1;
    if (type == GL_BITMAP) {
        size_t bits = len * im->comps;
        im->row_bytes = ((bits + 8 * a - 1) / (8 * a)) * a;
    } else {
        size_t s = (size_t)im->elem_size;
        size_t bytes = s * im->comps * len;
        im->row_bytes = s >= a ? bytes : ((bytes + a - 1) / a) * a;
    }
    return 1;
}

/* Where element (component) k of pixel x of row `row` is. For GL_BITMAP,
   the byte; *bit gets the bit's number in it. */
static const uint8_t *element(const struct gl_image_ref *im, int x, int row, int k, int *bit)
{
    const struct gl_pixelstore *st = im->store;
    size_t r = (size_t)(row + st->skip_rows);
    size_t i = (size_t)(x + st->skip_pixels) * im->comps + k;
    const uint8_t *p = im->base + r * im->row_bytes;
    if (im->type == GL_BITMAP) {
        int b = (int)(i & 7);
        *bit = st->lsb_first ? b : 7 - b;
        return p + i / 8;
    }
    return p + i * (size_t)im->elem_size;
}

static void swap_bytes(uint8_t *v, int n)
{
    for (int i = 0; i < n / 2; i++) {
        uint8_t t = v[i];
        v[i] = v[n - 1 - i];
        v[n - 1 - i] = t;
    }
}

/* One element as a float: normalized, or (integer formats) as it is. */
static float read_elem(const struct gl_image_ref *im, int x, int row, int k)
{
    int bit = 0;
    const uint8_t *p = element(im, x, row, k, &bit);
    if (im->type == GL_BITMAP)
        return (float)((*p >> bit) & 1);
    uint8_t v[4];
    memcpy(v, p, (size_t)im->elem_size);
    if (im->store->swap_bytes)
        swap_bytes(v, im->elem_size);
    int norm = !is_integer_format(im->format);
    switch (im->type) {
    case GL_UNSIGNED_BYTE: return norm ? v[0] / 255.0f : v[0];
    case GL_BYTE:          { int8_t b; memcpy(&b, v, 1); return norm ? (2.0f * b + 1.0f) / 255.0f : b; }
    case GL_UNSIGNED_SHORT:{ uint16_t s; memcpy(&s, v, 2); return norm ? s / 65535.0f : s; }
    case GL_SHORT:         { int16_t s; memcpy(&s, v, 2); return norm ? (2.0f * s + 1.0f) / 65535.0f : s; }
    case GL_UNSIGNED_INT:  { uint32_t u; memcpy(&u, v, 4); return norm ? (float)(u / 4294967295.0) : (float)u; }
    case GL_INT:           { int32_t i; memcpy(&i, v, 4); return norm ? (float)((2.0 * i + 1.0) / 4294967295.0) : (float)i; }
    default:               { float f; memcpy(&f, v, 4); return f; }
    }
}

static void write_elem(const struct gl_image_ref *im, int x, int row, int k, float f)
{
    int bit = 0;
    uint8_t *p = (uint8_t *)element(im, x, row, k, &bit);
    if (im->type == GL_BITMAP) {
        if (((int)f) & 1) *p |= (uint8_t)(1u << bit);
        else *p &= (uint8_t)~(1u << bit);
        return;
    }
    int norm = !is_integer_format(im->format);
    uint8_t v[4];
    if (norm && im->type != GL_FLOAT) {
        if (im->type == GL_BYTE || im->type == GL_SHORT || im->type == GL_INT) {
            if (f < -1.0f) f = -1.0f;
            if (f > 1.0f) f = 1.0f;
        } else {
            f = gl_clampf(f);
        }
    }
    switch (im->type) {
    case GL_UNSIGNED_BYTE: v[0] = (uint8_t)(norm ? f * 255.0f + 0.5f : f); break;
    case GL_BYTE:          { int8_t b = (int8_t)(norm ? (255.0f * f - 1.0f) / 2.0f : f); memcpy(v, &b, 1); break; }
    case GL_UNSIGNED_SHORT:{ uint16_t s = (uint16_t)(norm ? f * 65535.0f + 0.5f : f); memcpy(v, &s, 2); break; }
    case GL_SHORT:         { int16_t s = (int16_t)(norm ? (65535.0f * f - 1.0f) / 2.0f : f); memcpy(v, &s, 2); break; }
    case GL_UNSIGNED_INT:  { uint32_t u = (uint32_t)(norm ? f * 4294967295.0 + 0.5 : f); memcpy(v, &u, 4); break; }
    case GL_INT:           { int32_t i = (int32_t)(norm ? (4294967295.0 * f - 1.0) / 2.0 : f); memcpy(v, &i, 4); break; }
    default:               memcpy(v, &f, 4); break;
    }
    if (im->store->swap_bytes)
        swap_bytes(v, im->elem_size);
    memcpy(p, v, (size_t)im->elem_size);
}

void gl_image_read(const struct gl_image_ref *im, int x, int row, float out[4])
{
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    switch (im->format) {
    case GL_RED:   out[0] = read_elem(im, x, row, 0); break;
    case GL_GREEN: out[1] = read_elem(im, x, row, 0); break;
    case GL_BLUE:  out[2] = read_elem(im, x, row, 0); break;
    case GL_ALPHA: out[3] = read_elem(im, x, row, 0); break;
    case GL_LUMINANCE:
        out[0] = out[1] = out[2] = read_elem(im, x, row, 0);
        break;
    case GL_LUMINANCE_ALPHA:
        out[0] = out[1] = out[2] = read_elem(im, x, row, 0);
        out[3] = read_elem(im, x, row, 1);
        break;
    case GL_RGB: case GL_RGBA:
    case GL_BGR: case GL_BGRA: {
        int bgr = im->format == GL_BGR || im->format == GL_BGRA;
        out[bgr ? 2 : 0] = read_elem(im, x, row, 0);
        out[1] = read_elem(im, x, row, 1);
        out[bgr ? 0 : 2] = read_elem(im, x, row, 2);
        if (im->comps == 4)
            out[3] = read_elem(im, x, row, 3);
        break;
    }
    default:        /* depth, stencil, colour index: one value */
        out[0] = read_elem(im, x, row, 0);
        break;
    }
}

void gl_image_write(const struct gl_image_ref *im, int x, int row, const float in[4])
{
    switch (im->format) {
    case GL_RED:   write_elem(im, x, row, 0, in[0]); break;
    case GL_GREEN: write_elem(im, x, row, 0, in[1]); break;
    case GL_BLUE:  write_elem(im, x, row, 0, in[2]); break;
    case GL_ALPHA: write_elem(im, x, row, 0, in[3]); break;
    case GL_LUMINANCE:          /* luminance is R + G + B (the spec), clamped */
        write_elem(im, x, row, 0, gl_clampf(in[0] + in[1] + in[2]));
        break;
    case GL_LUMINANCE_ALPHA:
        write_elem(im, x, row, 0, gl_clampf(in[0] + in[1] + in[2]));
        write_elem(im, x, row, 1, in[3]);
        break;
    case GL_RGB: case GL_RGBA:
    case GL_BGR: case GL_BGRA: {
        int bgr = im->format == GL_BGR || im->format == GL_BGRA;
        write_elem(im, x, row, 0, in[bgr ? 2 : 0]);
        write_elem(im, x, row, 1, in[1]);
        write_elem(im, x, row, 2, in[bgr ? 0 : 2]);
        if (im->comps == 4)
            write_elem(im, x, row, 3, in[3]);
        break;
    }
    default:
        write_elem(im, x, row, 0, in[0]);
        break;
    }
}

void gl_pixel_transfer(gl_context *c, float rgba[4])
{
    rgba[0] = gl_clampf(rgba[0] * c->red_scale + c->red_bias);
    rgba[1] = gl_clampf(rgba[1] * c->green_scale + c->green_bias);
    rgba[2] = gl_clampf(rgba[2] * c->blue_scale + c->blue_bias);
    rgba[3] = gl_clampf(rgba[3] * c->alpha_scale + c->alpha_bias);
    /* GL_MAP_COLOR: each component looked up in its table (glPixelMap). */
    if (c->map_color)
        for (int k = 0; k < 4; k++) {
            int n = c->pixel_map_size[k];
            if (n > 0)
                rgba[k] = c->pixel_map[k][(int)lrintf(rgba[k] * (float)(n - 1))];
        }
}
