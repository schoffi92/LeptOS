/*
 * Selection and feedback: glRenderMode, glSelectBuffer, glFeedbackBuffer,
 * the name stack (glInitNames, glLoadName, glPushName, glPopName) and
 * glPassThrough.
 *
 * In GL_SELECT and GL_FEEDBACK modes nothing is drawn. Primitives go
 * through the whole pipeline up to the rasterizer (transform, lighting,
 * clipping, culling, the viewport), and then come here instead:
 *
 *   selection  any primitive that survives clipping is a hit; the depth
 *              range of the hits is kept, and when the name stack changes
 *              (or the mode ends) a hit record goes into the buffer:
 *              the number of names, min and max depth scaled to
 *              0 .. 2^32 - 1, then the names, bottom first;
 *   feedback   each primitive goes into the buffer as a token and its
 *              vertices in window coordinates, with as much of each as
 *              glFeedbackBuffer's type asks for (colour, texture
 *              coordinate, clip w).
 *
 * A buffer that fills up keeps what fit; glRenderMode then returns -1.
 */
#include <string.h>

#include "gl_internal.h"

void gl_select_init(gl_context *c)
{
    c->render_mode = GL_RENDER;
    c->fb_type = GL_2D;
}

/* ---- selection --------------------------------------------------------- */

static void select_word(gl_context *c, GLuint w)
{
    if (c->select_count < c->select_size)
        c->select_buf[c->select_count++] = w;
    else
        c->select_overflow = 1;
}

static GLuint depth_word(float z)
{
    double d = (double)gl_clampf(z) * 4294967295.0;
    return (GLuint)(d + 0.5);
}

/* The hit record for what drew since the last one, if anything did. */
static void write_hit(gl_context *c)
{
    if (!c->hit_flag)
        return;
    select_word(c, (GLuint)c->name_depth);
    select_word(c, depth_word(c->hit_min));
    select_word(c, depth_word(c->hit_max));
    for (int i = 0; i < c->name_depth; i++)
        select_word(c, c->name_stack[i]);
    c->select_hits++;
    c->hit_flag = GL_FALSE;
    c->hit_min = 1.0f;
    c->hit_max = 0.0f;
}

void gl_select_hit(gl_context *c, float z)
{
    c->hit_flag = GL_TRUE;
    if (z < c->hit_min) c->hit_min = z;
    if (z > c->hit_max) c->hit_max = z;
}

/* ---- feedback ---------------------------------------------------------- */

static void fb_value(gl_context *c, GLfloat v)
{
    if (c->fb_count < c->fb_size)
        c->fb_buf[c->fb_count++] = v;
    else
        c->fb_overflow = 1;
}

/* One vertex as the feedback type has it. */
static void fb_vertex(gl_context *c, const float win[3], float clip_w, const float *color,
                      const float *tex)
{
    fb_value(c, win[0]);
    fb_value(c, win[1]);
    if (c->fb_type != GL_2D)
        fb_value(c, win[2]);
    if (c->fb_type == GL_4D_COLOR_TEXTURE)
        fb_value(c, clip_w);
    if (c->fb_type == GL_3D_COLOR || c->fb_type == GL_3D_COLOR_TEXTURE ||
        c->fb_type == GL_4D_COLOR_TEXTURE)
        for (int i = 0; i < 4; i++)
            fb_value(c, color[i]);
    if (c->fb_type == GL_3D_COLOR_TEXTURE || c->fb_type == GL_4D_COLOR_TEXTURE)
        for (int i = 0; i < 4; i++)
            fb_value(c, tex[i]);
}

static void fb_gl_vertex(gl_context *c, const struct gl_vertex *v, const float *flat)
{
    float w = v->inv_w != 0.0f ? 1.0f / v->inv_w : 1.0f;
    fb_vertex(c, v->win, w, flat ? flat : &v->attr[A_R], &v->attr[A_S]);
}

/* ---- from the pipeline ------------------------------------------------- */

void gl_feedback_point(gl_context *c, const struct gl_vertex *v)
{
    if (c->render_mode == GL_SELECT) {
        gl_select_hit(c, v->win[2]);
        return;
    }
    fb_value(c, (GLfloat)GL_POINT_TOKEN);
    fb_gl_vertex(c, v, NULL);
}

void gl_feedback_line(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                      const float *flat)
{
    if (c->render_mode == GL_SELECT) {
        gl_select_hit(c, a->win[2]);
        gl_select_hit(c, b->win[2]);
        return;
    }
    /* The line stipple restarts where the rasterizer would restart it. */
    fb_value(c, (GLfloat)(c->stipple_counter == 0 ? GL_LINE_RESET_TOKEN : GL_LINE_TOKEN));
    c->stipple_counter = 1;
    fb_gl_vertex(c, a, flat);
    fb_gl_vertex(c, b, flat);
}

void gl_feedback_polygon(gl_context *c, const struct gl_vertex *v, int n, const float *flat)
{
    if (c->render_mode == GL_SELECT) {
        for (int i = 0; i < n; i++)
            gl_select_hit(c, v[i].win[2]);
        return;
    }
    fb_value(c, (GLfloat)GL_POLYGON_TOKEN);
    fb_value(c, (GLfloat)n);
    for (int i = 0; i < n; i++)
        fb_gl_vertex(c, &v[i], flat);
}

int gl_feedback_raster(gl_context *c, GLenum token)
{
    if (c->render_mode == GL_RENDER)
        return 0;
    /* Selection: the hit came from glRasterPos (spec, appendix B). */
    if (c->render_mode == GL_FEEDBACK && c->raster_valid) {
        fb_value(c, (GLfloat)token);
        fb_vertex(c, c->raster_pos, c->raster_pos[3], c->raster_color, c->unit[0].raster_tex);
    }
    return 1;
}

/* ---- the entry points -------------------------------------------------- */

GLint GLAPIENTRY glRenderMode(GLenum mode)
{
    GET_CONTEXT(0);
    OUTSIDE_BEGIN(0);
    if (mode != GL_RENDER && mode != GL_SELECT && mode != GL_FEEDBACK) {
        gl_error(c, GL_INVALID_ENUM);
        return 0;
    }
    if ((mode == GL_SELECT && !c->select_buf) || (mode == GL_FEEDBACK && !c->fb_buf)) {
        gl_error(c, GL_INVALID_OPERATION);
        return 0;
    }
    /* What the mode being left returns. */
    GLint result = 0;
    switch (c->render_mode) {
    case GL_SELECT:
        write_hit(c);
        result = c->select_overflow ? -1 : c->select_hits;
        break;
    case GL_FEEDBACK:
        result = c->fb_overflow ? -1 : (GLint)c->fb_count;
        break;
    }
    c->render_mode = mode;
    c->select_count = 0;
    c->select_hits = 0;
    c->select_overflow = 0;
    c->hit_flag = GL_FALSE;
    c->hit_min = 1.0f;
    c->hit_max = 0.0f;
    c->name_depth = 0;
    c->fb_count = 0;
    c->fb_overflow = 0;
    return result;
}

void GLAPIENTRY glSelectBuffer(GLsizei size, GLuint *buffer)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (size < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (c->render_mode == GL_SELECT) { gl_error(c, GL_INVALID_OPERATION); return; }
    c->select_buf = buffer;
    c->select_size = size;
}

void GLAPIENTRY glFeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (type != GL_2D && type != GL_3D && type != GL_3D_COLOR &&
        type != GL_3D_COLOR_TEXTURE && type != GL_4D_COLOR_TEXTURE) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (size < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (c->render_mode == GL_FEEDBACK) { gl_error(c, GL_INVALID_OPERATION); return; }
    c->fb_buf = buffer;
    c->fb_size = size;
    c->fb_type = type;
}

/* The name stack: only selection uses it; in the other modes these
   commands do nothing. */
void GLAPIENTRY glInitNames(void)
{
    GET_CONTEXT();
    LIST_SAVE0(OP_INIT_NAMES);
    OUTSIDE_BEGIN();
    if (c->render_mode != GL_SELECT)
        return;
    write_hit(c);
    c->name_depth = 0;
}

void GLAPIENTRY glLoadName(GLuint name)
{
    GET_CONTEXT();
    LIST_SAVE(OP_LOAD_NAME, AU(name));
    OUTSIDE_BEGIN();
    if (c->render_mode != GL_SELECT)
        return;
    if (c->name_depth == 0) { gl_error(c, GL_INVALID_OPERATION); return; }
    write_hit(c);
    c->name_stack[c->name_depth - 1] = name;
}

void GLAPIENTRY glPushName(GLuint name)
{
    GET_CONTEXT();
    LIST_SAVE(OP_PUSH_NAME, AU(name));
    OUTSIDE_BEGIN();
    if (c->render_mode != GL_SELECT)
        return;
    if (c->name_depth >= LGL_MAX_NAME_DEPTH) { gl_error(c, GL_STACK_OVERFLOW); return; }
    write_hit(c);
    c->name_stack[c->name_depth++] = name;
}

void GLAPIENTRY glPopName(void)
{
    GET_CONTEXT();
    LIST_SAVE0(OP_POP_NAME);
    OUTSIDE_BEGIN();
    if (c->render_mode != GL_SELECT)
        return;
    if (c->name_depth == 0) { gl_error(c, GL_STACK_UNDERFLOW); return; }
    write_hit(c);
    c->name_depth--;
}

void GLAPIENTRY glPassThrough(GLfloat token)
{
    GET_CONTEXT();
    LIST_SAVE(OP_PASS_THROUGH, AF(token));
    OUTSIDE_BEGIN();
    if (c->render_mode != GL_FEEDBACK)
        return;
    fb_value(c, (GLfloat)GL_PASS_THROUGH_TOKEN);
    fb_value(c, token);
}
