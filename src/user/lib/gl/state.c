/*
 * The state that shapes rasterization and the framebuffer: viewport and
 * depth range, culling and polygon modes, shading, point size and line
 * width, depth test settings, colour mask, and glClear.
 */
#include <string.h>

#include "gl_internal.h"

void GLAPIENTRY glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    GET_CONTEXT();
    LIST_SAVE(OP_VIEWPORT, AI(x), AI(y), AI(width), AI(height));
    OUTSIDE_BEGIN();
    if (width < 0 || height < 0) {
        gl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->vp_x = x;
    c->vp_y = y;
    c->vp_w = width > GL_MAX_VIEWPORT ? GL_MAX_VIEWPORT : width;
    c->vp_h = height > GL_MAX_VIEWPORT ? GL_MAX_VIEWPORT : height;
}

void GLAPIENTRY glDepthRange(GLclampd near_val, GLclampd far_val)
{
    GET_CONTEXT();
    LIST_SAVE(OP_DEPTH_RANGE, AD(near_val), AD(far_val));
    OUTSIDE_BEGIN();
    c->near_val = gl_clampf((float)near_val);
    c->far_val = gl_clampf((float)far_val);
}

void GLAPIENTRY glShadeModel(GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_SHADE_MODEL, AE(mode));
    OUTSIDE_BEGIN();
    if (mode != GL_FLAT && mode != GL_SMOOTH) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->shade_model = mode;
}

void GLAPIENTRY glCullFace(GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_CULL_FACE, AE(mode));
    OUTSIDE_BEGIN();
    if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->cull_face = mode;
}

void GLAPIENTRY glFrontFace(GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_FRONT_FACE, AE(mode));
    OUTSIDE_BEGIN();
    if (mode != GL_CW && mode != GL_CCW) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->front_face = mode;
}

void GLAPIENTRY glPolygonMode(GLenum face, GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_POLYGON_MODE, AE(face), AE(mode));
    OUTSIDE_BEGIN();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (face != GL_BACK)
        c->poly_mode[0] = mode;
    if (face != GL_FRONT)
        c->poly_mode[1] = mode;
}

void GLAPIENTRY glPointSize(GLfloat size)
{
    GET_CONTEXT();
    LIST_SAVE(OP_POINT_SIZE, AF(size));
    OUTSIDE_BEGIN();
    if (size <= 0.0f) {
        gl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->point_size = size > GL_MAX_POINT_SIZE ? GL_MAX_POINT_SIZE : size;
}

/* GL_ARB_point_parameters (GL 1.4's glPointParameter): sizes by distance. */
void GLAPIENTRY glPointParameterfvARB(GLenum pname, const GLfloat *p)
{
    GET_CONTEXT();
    float a2 = pname == GL_POINT_DISTANCE_ATTENUATION_ARB ? p[1] : 0;
    float a3 = pname == GL_POINT_DISTANCE_ATTENUATION_ARB ? p[2] : 0;
    LIST_SAVE(OP_POINT_PARAMETER, AE(pname), AF(p[0]), AF(a2), AF(a3));
    OUTSIDE_BEGIN();
    switch (pname) {
    case GL_POINT_SIZE_MIN_ARB:
    case GL_POINT_SIZE_MAX_ARB:
    case GL_POINT_FADE_THRESHOLD_SIZE_ARB:
        if (p[0] < 0.0f) {
            gl_error(c, GL_INVALID_VALUE);
            return;
        }
        if (pname == GL_POINT_SIZE_MIN_ARB) c->point_min = p[0];
        else if (pname == GL_POINT_SIZE_MAX_ARB) c->point_max = p[0];
        else c->point_fade = p[0];
        break;
    case GL_POINT_DISTANCE_ATTENUATION_ARB:
        c->point_atten[0] = p[0];
        c->point_atten[1] = p[1];
        c->point_atten[2] = p[2];
        break;
    default:
        gl_error(c, GL_INVALID_ENUM);
    }
}

void GLAPIENTRY glPointParameterfARB(GLenum pname, GLfloat param)
{
    if (pname == GL_POINT_DISTANCE_ATTENUATION_ARB) {   /* takes three: fv only */
        GET_CONTEXT();
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    GLfloat p[3] = { param, 0, 0 };
    glPointParameterfvARB(pname, p);
}

/* The same under GL_EXT_point_parameters' and GL 1.4's names. */
void GLAPIENTRY glPointParameterfEXT(GLenum pname, GLfloat param) { glPointParameterfARB(pname, param); }
void GLAPIENTRY glPointParameterfvEXT(GLenum pname, const GLfloat *p) { glPointParameterfvARB(pname, p); }
void GLAPIENTRY glPointParameterf(GLenum pname, GLfloat param) { glPointParameterfARB(pname, param); }
void GLAPIENTRY glPointParameterfv(GLenum pname, const GLfloat *p) { glPointParameterfvARB(pname, p); }

void GLAPIENTRY glLineWidth(GLfloat width)
{
    GET_CONTEXT();
    LIST_SAVE(OP_LINE_WIDTH, AF(width));
    OUTSIDE_BEGIN();
    if (width <= 0.0f) {
        gl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->line_width = width > GL_MAX_LINE_WIDTH ? GL_MAX_LINE_WIDTH : width;
}

void GLAPIENTRY glDepthFunc(GLenum func)
{
    GET_CONTEXT();
    LIST_SAVE(OP_DEPTH_FUNC, AE(func));
    OUTSIDE_BEGIN();
    if (func < GL_NEVER || func > GL_ALWAYS) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->depth_func = func;
}

void GLAPIENTRY glDepthMask(GLboolean flag)
{
    GET_CONTEXT();
    LIST_SAVE(OP_DEPTH_MASK, AU(flag));
    OUTSIDE_BEGIN();
    c->depth_mask = flag ? GL_TRUE : GL_FALSE;
}

void GLAPIENTRY glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    GET_CONTEXT();
    LIST_SAVE(OP_COLOR_MASK, AU(r), AU(g), AU(b), AU(a));
    OUTSIDE_BEGIN();
    c->color_mask[0] = r ? GL_TRUE : GL_FALSE;
    c->color_mask[1] = g ? GL_TRUE : GL_FALSE;
    c->color_mask[2] = b ? GL_TRUE : GL_FALSE;
    c->color_mask[3] = a ? GL_TRUE : GL_FALSE;
    gl_update_color_mask(c);
}

void GLAPIENTRY glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    GET_CONTEXT();
    LIST_SAVE(OP_CLEAR_COLOR, AF(r), AF(g), AF(b), AF(a));
    OUTSIDE_BEGIN();
    c->clear_color[0] = gl_clampf(r);
    c->clear_color[1] = gl_clampf(g);
    c->clear_color[2] = gl_clampf(b);
    c->clear_color[3] = gl_clampf(a);
}

void GLAPIENTRY glClearDepth(GLclampd depth)
{
    GET_CONTEXT();
    LIST_SAVE(OP_CLEAR_DEPTH, AD(depth));
    OUTSIDE_BEGIN();
    c->clear_depth = gl_clampf((float)depth);
}

void GLAPIENTRY glClearStencil(GLint s)
{
    GET_CONTEXT();
    LIST_SAVE(OP_CLEAR_STENCIL, AI(s));
    OUTSIDE_BEGIN();
    c->clear_stencil = s;
}

/* glClear fills the buffers named, inside the scissor box (when the
   scissor test is on), with the colour, depth and stencil masks applied. */
void GLAPIENTRY glClear(GLbitfield mask)
{
    GET_CONTEXT();
    LIST_SAVE(OP_CLEAR, AU(mask));
    OUTSIDE_BEGIN();
    if (mask & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
                             GL_STENCIL_BUFFER_BIT | GL_ACCUM_BUFFER_BIT)) {
        gl_error(c, GL_INVALID_VALUE);
        return;
    }
    int x0, y0, x1, y1;
    if (!gl_scissor_box(c, &x0, &y0, &x1, &y1))
        return;
    uint32_t color = gl_pack_color(c->clear_color);
    uint32_t m = c->color_write_mask;
    uint8_t sm = (uint8_t)c->stencil_write_mask, sv = (uint8_t)(c->clear_stencil & sm);
    for (int y = y0; y <= y1; y++) {
        size_t row = (size_t)y * c->width;
        if ((mask & GL_COLOR_BUFFER_BIT) && m) {
            uint32_t *p = &c->color[row];
            for (int x = x0; x <= x1; x++)
                p[x] = (p[x] & ~m) | (color & m);
        }
        if ((mask & GL_DEPTH_BUFFER_BIT) && c->depth && c->depth_mask)
            for (int x = x0; x <= x1; x++)
                c->depth[row + x] = c->clear_depth;
        if ((mask & GL_STENCIL_BUFFER_BIT) && c->stencil && sm)
            for (int x = x0; x <= x1; x++)
                c->stencil[row + x] = (uint8_t)((c->stencil[row + x] & ~sm) | sv);
    }
}

/* glDrawBuffer, glReadBuffer. There is one colour buffer: it is both the
   front and the back buffer (lglSwapWindow shows it). Stereo and
   auxiliary buffers do not exist; GL_NONE draws no colour. */
static int buffer_kind(GLenum b, int draw)
{
    switch (b) {
    case GL_FRONT: case GL_BACK: case GL_LEFT: case GL_FRONT_LEFT: case GL_BACK_LEFT:
        return 1;
    case GL_FRONT_AND_BACK:
        return draw ? 1 : -1;
    case GL_NONE:
        return draw ? 1 : -1;
    case GL_RIGHT: case GL_FRONT_RIGHT: case GL_BACK_RIGHT:
    case GL_AUX0: case GL_AUX1: case GL_AUX2: case GL_AUX3:
        return 0;               /* a buffer that is not there */
    }
    return -1;
}

void GLAPIENTRY glDrawBuffer(GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_DRAW_BUFFER, AE(mode));
    OUTSIDE_BEGIN();
    int k = buffer_kind(mode, 1);
    if (k < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    if (k == 0) { gl_error(c, GL_INVALID_OPERATION); return; }
    c->draw_buffer = mode;
    gl_update_color_mask(c);
}

void GLAPIENTRY glReadBuffer(GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_READ_BUFFER, AE(mode));
    OUTSIDE_BEGIN();
    int k = buffer_kind(mode, 0);
    if (k < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    if (k == 0) { gl_error(c, GL_INVALID_OPERATION); return; }
    c->read_buffer = mode;
}
