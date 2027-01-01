/*
 * The per-fragment operations: what happens to a fragment between the
 * rasterizer and the framebuffer, in the order GL defines (chapters 3.8
 * to 4.1 of the spec). Any test that fails throws the fragment away.
 *
 *   polygon stipple  GL_POLYGON_STIPPLE: a 32 x 32 pattern of holes
 *   scissor test     GL_SCISSOR_TEST: inside glScissor's box only
 *   texturing        texture.c: the texel, combined with the colour
 *   fog              GL_FOG: mix towards the fog colour with distance
 *   alpha test       GL_ALPHA_TEST: compare alpha with glAlphaFunc's value
 *   stencil test     GL_STENCIL_TEST: compare with the stencil buffer;
 *                    glStencilOp says how the stencil value changes when
 *                    this test fails, the depth test fails, or both pass
 *   depth test       GL_DEPTH_TEST: compare with the depth buffer
 *   blending         GL_BLEND: source * factor + destination * factor
 *   logic op         GL_COLOR_LOGIC_OP: bitwise, instead of blending
 *   masks            glColorMask, glDepthMask, glStencilMask
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

static int compare(GLenum func, float a, float b)
{
    switch (func) {
    case GL_NEVER:    return 0;
    case GL_LESS:     return a < b;
    case GL_EQUAL:    return a == b;
    case GL_LEQUAL:   return a <= b;
    case GL_GREATER:  return a > b;
    case GL_NOTEQUAL: return a != b;
    case GL_GEQUAL:   return a >= b;
    default:          return 1;     /* GL_ALWAYS */
    }
}

void gl_update_color_mask(gl_context *c)
{
    uint32_t m = 0;
    if (c->color_mask[0]) m |= 0x00FF0000u;
    if (c->color_mask[1]) m |= 0x0000FF00u;
    if (c->color_mask[2]) m |= 0x000000FFu;
    if (c->color_mask[3]) m |= 0xFF000000u;
    if (c->draw_buffer == GL_NONE)
        m = 0;                  /* glDrawBuffer(GL_NONE) */
    c->color_write_mask = m;
}

/* The pixels drawing may touch: the buffer, cut to the scissor box. 0 if
   none. Bounds are inclusive. */
int gl_scissor_box(gl_context *c, int *x0, int *y0, int *x1, int *y1)
{
    *x0 = 0; *y0 = 0; *x1 = c->width - 1; *y1 = c->height - 1;
    if (c->scissor_test) {
        if (c->sc_x > *x0) *x0 = c->sc_x;
        if (c->sc_y > *y0) *y0 = c->sc_y;
        if (c->sc_x + c->sc_w - 1 < *x1) *x1 = c->sc_x + c->sc_w - 1;
        if (c->sc_y + c->sc_h - 1 < *y1) *y1 = c->sc_y + c->sc_h - 1;
    }
    return *x0 <= *x1 && *y0 <= *y1;
}

static void stencil_op(gl_context *c, GLenum op, uint8_t *s)
{
    int v = *s;
    switch (op) {
    case GL_KEEP:    return;
    case GL_ZERO:    v = 0; break;
    case GL_REPLACE: v = c->stencil_ref; break;
    case GL_INCR:    v = v < 255 ? v + 1 : 255; break;
    case GL_DECR:    v = v > 0 ? v - 1 : 0; break;
    case GL_INVERT:  v = ~v; break;
    }
    uint8_t m = (uint8_t)c->stencil_write_mask;
    *s = (uint8_t)((*s & ~m) | (v & m));
}

/* A blend factor for one channel k (alpha: k = 3). */
static float factor(GLenum f, const float *src, const float *dst, int k)
{
    switch (f) {
    case GL_ZERO:                return 0.0f;
    case GL_ONE:                 return 1.0f;
    case GL_SRC_COLOR:           return src[k];
    case GL_ONE_MINUS_SRC_COLOR: return 1.0f - src[k];
    case GL_DST_COLOR:           return dst[k];
    case GL_ONE_MINUS_DST_COLOR: return 1.0f - dst[k];
    case GL_SRC_ALPHA:           return src[3];
    case GL_ONE_MINUS_SRC_ALPHA: return 1.0f - src[3];
    case GL_DST_ALPHA:           return dst[3];
    case GL_ONE_MINUS_DST_ALPHA: return 1.0f - dst[3];
    case GL_SRC_ALPHA_SATURATE:
        if (k == 3) return 1.0f;
        return src[3] < 1.0f - dst[3] ? src[3] : 1.0f - dst[3];
    }
    return 0.0f;
}

static uint32_t logic_op(GLenum op, uint32_t s, uint32_t d)
{
    switch (op) {
    case GL_CLEAR:         return 0;
    case GL_AND:           return s & d;
    case GL_AND_REVERSE:   return s & ~d;
    case GL_COPY:          return s;
    case GL_AND_INVERTED:  return ~s & d;
    case GL_NOOP:          return d;
    case GL_XOR:           return s ^ d;
    case GL_OR:            return s | d;
    case GL_NOR:           return ~(s | d);
    case GL_EQUIV:         return ~(s ^ d);
    case GL_INVERT:        return ~d;
    case GL_OR_REVERSE:    return s | ~d;
    case GL_COPY_INVERTED: return ~s;
    case GL_OR_INVERTED:   return ~s | d;
    case GL_NAND:          return ~(s & d);
    default:               return 0xFFFFFFFFu;     /* GL_SET */
    }
}

void gl_fragment(gl_context *c, int x, int y, float z, float *attr,
                 const struct gl_frag_info *fi)
{
    if (fi && fi->polygon && c->poly_stipple &&
        !(c->poly_stipple_mask[y & 31] & (0x80000000u >> (x & 31))))
        return;

    if (c->scissor_test &&
        (x < c->sc_x || y < c->sc_y || x >= c->sc_x + c->sc_w || y >= c->sc_y + c->sc_h))
        return;

    /* Texturing (GL_ARB_multitexture): the texture units in order, unit 0
       first. Each unit with a texture (gl_unit_texture(c, u) != NULL)
       applies it with gl_texture_fragment(c, u, t, attr, fi): its
       environment combines its texel with the colour in attr[A_R..A_A],
       which is what the unit before it made (for unit 0: the primitive's
       colour), and leaves the result there for the next one. A unit
       without a texture passes the colour on as it is. Units past
       gl_units_used(c) have none. primary: the colour before them all
       (GL_EXT_texture_env_combine's GL_PRIMARY_COLOR_EXT), kept only when
       a unit combines: only combine reads it. */
    int tex_units = gl_units_used(c);
    float primary[4];
    if (c->combine_units)
        memcpy(primary, &attr[A_R], sizeof primary);
    for (int i=0; i < tex_units; i++) {
        struct gl_texture *t = gl_unit_texture(c, i);
        if (t)
            gl_texture_fragment(c, i, t, attr, primary, fi);
    }

    if (c->fog) {
        float d = attr[A_FOG], f;
        switch (c->fog_mode) {
        case GL_LINEAR:
            f = c->fog_end != c->fog_start ? (c->fog_end - d) / (c->fog_end - c->fog_start) : 1.0f;
            break;
        case GL_EXP:
            f = expf(-c->fog_density * d);
            break;
        default: {          /* GL_EXP2 */
            float e = c->fog_density * d;
            f = expf(-e * e);
            break;
        }
        }
        f = gl_clampf(f);
        for (int k = 0; k < 3; k++)
            attr[A_R + k] = f * attr[A_R + k] + (1.0f - f) * c->fog_color[k];
    }

    if (c->alpha_test && !compare(c->alpha_func, gl_clampf(attr[A_A]), c->alpha_ref))
        return;

    if (z < 0.0f) z = 0.0f;
    if (z > 1.0f) z = 1.0f;
    size_t at = (size_t)y * c->width + x;

    /* Without a stencil (or depth) buffer, that test always passes. */
    uint8_t *s = c->stencil_test && c->stencil ? &c->stencil[at] : NULL;
    if (s) {
        int m = (int)c->stencil_value_mask & 0xFF;
        if (!compare(c->stencil_func, (float)(c->stencil_ref & m), (float)(*s & m))) {
            stencil_op(c, c->stencil_fail, s);
            return;
        }
    }
    if (c->depth_test && c->depth) {
        if (!compare(c->depth_func, z, c->depth[at])) {
            if (s)
                stencil_op(c, c->stencil_zfail, s);
            return;
        }
        if (c->depth_mask)
            c->depth[at] = z;
    }
    if (s)
        stencil_op(c, c->stencil_zpass, s);

    uint32_t color;
    if (c->logic_op) {
        color = logic_op(c->logic_op_mode, gl_pack_color(&attr[A_R]), c->color[at]);
    } else if (c->blend) {
        float src[4], dst[4], out[4];
        for (int k = 0; k < 4; k++)
            src[k] = gl_clampf(attr[A_R + k]);
        gl_unpack_color(c->color[at], dst);
        for (int k = 0; k < 4; k++)
            out[k] = src[k] * factor(c->blend_src, src, dst, k) +
                     dst[k] * factor(c->blend_dst, src, dst, k);
        color = gl_pack_color(out);
    } else {
        color = gl_pack_color(&attr[A_R]);
    }
    uint32_t m = c->color_write_mask;
    c->color[at] = (c->color[at] & ~m) | (color & m);
}
