/*
 * The state setters for the per-fragment operations (fragment.c), fog,
 * polygon offset and the line stipple: glScissor, glAlphaFunc,
 * glStencilFunc, glStencilOp, glStencilMask, glBlendFunc, glLogicOp,
 * glFog, glPolygonOffset, glLineStipple. Each checks its arguments
 * (GL_INVALID_ENUM, GL_INVALID_VALUE) and stores them; nothing else.
 */
#include "gl_internal.h"

static int is_func(GLenum f)
{
    return f >= GL_NEVER && f <= GL_ALWAYS;
}

void GLAPIENTRY glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    GET_CONTEXT();
    LIST_SAVE(OP_SCISSOR, AI(x), AI(y), AI(width), AI(height));
    OUTSIDE_BEGIN();
    if (width < 0 || height < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    c->sc_x = x;
    c->sc_y = y;
    c->sc_w = width;
    c->sc_h = height;
}

void GLAPIENTRY glAlphaFunc(GLenum func, GLclampf ref)
{
    GET_CONTEXT();
    LIST_SAVE(OP_ALPHA_FUNC, AE(func), AF(ref));
    OUTSIDE_BEGIN();
    if (!is_func(func)) { gl_error(c, GL_INVALID_ENUM); return; }
    c->alpha_func = func;
    c->alpha_ref = gl_clampf(ref);
}

void GLAPIENTRY glStencilFunc(GLenum func, GLint ref, GLuint mask)
{
    GET_CONTEXT();
    LIST_SAVE(OP_STENCIL_FUNC, AE(func), AI(ref), AU(mask));
    OUTSIDE_BEGIN();
    if (!is_func(func)) { gl_error(c, GL_INVALID_ENUM); return; }
    c->stencil_func = func;
    /* ref is clamped to what the 8-bit buffer can hold. */
    c->stencil_ref = ref < 0 ? 0 : ref > 255 ? 255 : ref;
    c->stencil_value_mask = mask;
}

static int is_stencil_op(GLenum op)
{
    return op == GL_KEEP || op == GL_ZERO || op == GL_REPLACE || op == GL_INCR ||
           op == GL_DECR || op == GL_INVERT;
}

void GLAPIENTRY glStencilOp(GLenum fail, GLenum zfail, GLenum zpass)
{
    GET_CONTEXT();
    LIST_SAVE(OP_STENCIL_OP, AE(fail), AE(zfail), AE(zpass));
    OUTSIDE_BEGIN();
    if (!is_stencil_op(fail) || !is_stencil_op(zfail) || !is_stencil_op(zpass)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->stencil_fail = fail;
    c->stencil_zfail = zfail;
    c->stencil_zpass = zpass;
}

void GLAPIENTRY glStencilMask(GLuint mask)
{
    GET_CONTEXT();
    LIST_SAVE(OP_STENCIL_MASK, AU(mask));
    OUTSIDE_BEGIN();
    c->stencil_write_mask = mask;
}

static int is_blend_factor(GLenum f, int src)
{
    switch (f) {
    case GL_ZERO: case GL_ONE:
    case GL_SRC_ALPHA: case GL_ONE_MINUS_SRC_ALPHA:
    case GL_DST_ALPHA: case GL_ONE_MINUS_DST_ALPHA:
        return 1;
    case GL_DST_COLOR: case GL_ONE_MINUS_DST_COLOR: case GL_SRC_ALPHA_SATURATE:
        return src;         /* GL 1.1: source factors only */
    case GL_SRC_COLOR: case GL_ONE_MINUS_SRC_COLOR:
        return !src;        /* GL 1.1: destination factors only */
    }
    return 0;
}

void GLAPIENTRY glBlendFunc(GLenum sfactor, GLenum dfactor)
{
    GET_CONTEXT();
    LIST_SAVE(OP_BLEND_FUNC, AE(sfactor), AE(dfactor));
    OUTSIDE_BEGIN();
    if (!is_blend_factor(sfactor, 1) || !is_blend_factor(dfactor, 0)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->blend_src = sfactor;
    c->blend_dst = dfactor;
}

void GLAPIENTRY glLogicOp(GLenum op)
{
    GET_CONTEXT();
    LIST_SAVE(OP_LOGIC_OP, AE(op));
    OUTSIDE_BEGIN();
    if (op < GL_CLEAR || op > GL_SET) { gl_error(c, GL_INVALID_ENUM); return; }
    c->logic_op_mode = op;
}

static void fog(GLenum pname, const GLfloat *p)
{
    GET_CONTEXT();
    LIST_SAVE(OP_FOG, AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    OUTSIDE_BEGIN();
    switch (pname) {
    case GL_FOG_MODE: {
        GLenum m = (GLenum)p[0];
        if (m != GL_LINEAR && m != GL_EXP && m != GL_EXP2) { gl_error(c, GL_INVALID_ENUM); return; }
        c->fog_mode = m;
        break;
    }
    case GL_FOG_DENSITY:
        if (p[0] < 0.0f) { gl_error(c, GL_INVALID_VALUE); return; }
        c->fog_density = p[0];
        break;
    case GL_FOG_START: c->fog_start = p[0]; break;
    case GL_FOG_END:   c->fog_end = p[0]; break;
    case GL_FOG_COLOR:
        for (int i = 0; i < 4; i++)
            c->fog_color[i] = gl_clampf(p[i]);
        break;
    case GL_FOG_INDEX: break;       /* colour-index mode only */
    default: gl_error(c, GL_INVALID_ENUM);
    }
}

void GLAPIENTRY glFogf(GLenum pname, GLfloat param)
{
    GLfloat p[4] = { param, 0, 0, 0 };
    if (pname == GL_FOG_COLOR) { GET_CONTEXT(); gl_error(c, GL_INVALID_ENUM); return; }
    fog(pname, p);
}

void GLAPIENTRY glFogi(GLenum pname, GLint param) { glFogf(pname, (GLfloat)param); }

void GLAPIENTRY glFogfv(GLenum pname, const GLfloat *params)
{
    GLfloat p[4] = { params[0], 0, 0, 0 };
    if (pname == GL_FOG_COLOR)
        for (int i = 0; i < 4; i++) p[i] = params[i];
    fog(pname, p);
}

void GLAPIENTRY glFogiv(GLenum pname, const GLint *params)
{
    GLfloat p[4] = { (GLfloat)params[0], 0, 0, 0 };
    if (pname == GL_FOG_COLOR)      /* integers map the whole range to -1..1 */
        for (int i = 0; i < 4; i++) p[i] = (float)((2.0 * params[i] + 1.0) / 4294967295.0);
    fog(pname, p);
}

void GLAPIENTRY glPolygonOffset(GLfloat factor, GLfloat units)
{
    GET_CONTEXT();
    LIST_SAVE(OP_POLYGON_OFFSET, AF(factor), AF(units));
    OUTSIDE_BEGIN();
    c->offset_factor = factor;
    c->offset_units = units;
}

void GLAPIENTRY glLineStipple(GLint factor, GLushort pattern)
{
    GET_CONTEXT();
    LIST_SAVE(OP_LINE_STIPPLE, AI(factor), AU(pattern));
    OUTSIDE_BEGIN();
    c->stipple_factor = factor < 1 ? 1 : factor > 256 ? 256 : factor;
    c->stipple_pattern = pattern;
}

/* Colour-index mode does not exist here; these are accepted. */
void GLAPIENTRY glClearIndex(GLfloat c_) { (void)c_; }
void GLAPIENTRY glIndexMask(GLuint mask) { (void)mask; }
