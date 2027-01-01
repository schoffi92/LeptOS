/*
 * The matrix stacks: modelview, projection, texture.
 *
 * GL keeps matrices column-major: element (row r, column c) is m[c*4 + r],
 * so the translation of a matrix is m[12], m[13], m[14]. Every operation
 * multiplies the top of the current stack on the right: glTranslate then
 * glRotate rotates the object first, then moves it.
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

static const float identity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };

void gl_mat_mul(float *out, const float *a, const float *b)
{
    float r[16];
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++)
            r[col * 4 + row] = a[0 * 4 + row] * b[col * 4 + 0] + a[1 * 4 + row] * b[col * 4 + 1] +
                               a[2 * 4 + row] * b[col * 4 + 2] + a[3 * 4 + row] * b[col * 4 + 3];
    memcpy(out, r, sizeof r);
}

void gl_mat_transform(float out[4], const float *m, const float in[4])
{
    float x = in[0], y = in[1], z = in[2], w = in[3];
    out[0] = m[0] * x + m[4] * y + m[8]  * z + m[12] * w;
    out[1] = m[1] * x + m[5] * y + m[9]  * z + m[13] * w;
    out[2] = m[2] * x + m[6] * y + m[10] * z + m[14] * w;
    out[3] = m[3] * x + m[7] * y + m[11] * z + m[15] * w;
}

void gl_matrix_init(gl_context *c)
{
    enum { N = 2 + LGL_MAX_TEXTURE_UNITS };
    struct gl_matrix_stack *s[N] = { &c->modelview, &c->projection };
    int max[N] = { GL_MAX_MODELVIEW_DEPTH, GL_MAX_PROJECTION_DEPTH };
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
        s[2 + u] = &c->unit[u].matrix;
        max[2 + u] = GL_MAX_TEXTURE_DEPTH;
    }
    for (int i = 0; i < N; i++) {
        s[i]->depth = 0;
        s[i]->max = max[i];
        memcpy(s[i]->m[0], identity, sizeof identity);
    }
    c->matrix_mode = GL_MODELVIEW;
    c->cur_stack = &c->modelview;
    c->mvp_dirty = 1;
    c->mv_inv_dirty = 1;
}

/* The inverse of a 4x4 matrix by cofactors (Cramer's rule): each element
   of the inverse is a 3x3 minor of m, signed, over the determinant. */
int gl_mat_invert(float *out, const float *m)
{
    float inv[16];
    inv[0]  =  m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15]
             + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4]  = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15]
             - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8]  =  m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15]
             + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14]
             - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1]  = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15]
             - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5]  =  m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15]
             + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9]  = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15]
             - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] =  m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14]
             + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2]  =  m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15]
             + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6]  = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15]
             - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] =  m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15]
             + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14]
             - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3]  = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11]
             - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7]  =  m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11]
             + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11]
             - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] =  m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10]
             + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0f)
        return 0;
    float r = 1.0f / det;
    for (int i = 0; i < 16; i++)
        out[i] = inv[i] * r;
    return 1;
}

/* The inverse of the current modelview matrix, recomputed when it
   changed. A singular one (a scale by 0) gives the identity. */
const float *gl_modelview_inverse(gl_context *c)
{
    if (c->mv_inv_dirty) {
        if (!gl_mat_invert(c->mv_inv, c->modelview.m[c->modelview.depth]))
            memcpy(c->mv_inv, identity, sizeof identity);
        c->mv_inv_dirty = 0;
    }
    return c->mv_inv;
}

void gl_update_mvp(gl_context *c)
{
    if (!c->mvp_dirty)
        return;
    gl_mat_mul(c->mvp, c->projection.m[c->projection.depth], c->modelview.m[c->modelview.depth]);
    c->mvp_dirty = 0;
}

static float *top(gl_context *c)
{
    return c->cur_stack->m[c->cur_stack->depth];
}

static void changed(gl_context *c)
{
    if (c->cur_stack == &c->modelview || c->cur_stack == &c->projection)
        c->mvp_dirty = 1;
    if (c->cur_stack == &c->modelview)
        c->mv_inv_dirty = 1;
}

static void mult(gl_context *c, const float *m)
{
    gl_mat_mul(top(c), top(c), m);
    changed(c);
}

void GLAPIENTRY glMatrixMode(GLenum mode)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_MATRIX_MODE, AE(mode));
    OUTSIDE_BEGIN();
    switch (mode) {
    case GL_MODELVIEW:  c->cur_stack = &c->modelview; break;
    case GL_PROJECTION: c->cur_stack = &c->projection; break;
    case GL_TEXTURE:    c->cur_stack = &TU(c)->matrix; break;      /* the active unit's */
    default: gl_error(c, GL_INVALID_ENUM); return;
    }
    c->matrix_mode = mode;
}

void GLAPIENTRY glLoadIdentity(void)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE0(OP_LOAD_IDENTITY);
    OUTSIDE_BEGIN();
    memcpy(top(c), identity, sizeof identity);
    changed(c);
}

static int save_matrix(gl_context *c, int op, const GLfloat *m)
{
    union gl_arg a[16];
    for (int i = 0; i < 16; i++)
        a[i].f = m[i];
    return gl_list_save(c, op, 16, a);
}

void GLAPIENTRY glLoadMatrixf(const GLfloat *m)
{
    GET_VERTEX_CONTEXT();
    if (c->list_mode && save_matrix(c, OP_LOAD_MATRIX, m)) return;
    OUTSIDE_BEGIN();
    memcpy(top(c), m, 16 * sizeof(float));
    changed(c);
}

void GLAPIENTRY glLoadMatrixd(const GLdouble *m)
{
    float f[16];
    for (int i = 0; i < 16; i++)
        f[i] = (float)m[i];
    glLoadMatrixf(f);
}

void GLAPIENTRY glMultMatrixf(const GLfloat *m)
{
    GET_VERTEX_CONTEXT();
    if (c->list_mode && save_matrix(c, OP_MULT_MATRIX, m)) return;
    OUTSIDE_BEGIN();
    mult(c, m);
}

void GLAPIENTRY glMultMatrixd(const GLdouble *m)
{
    float f[16];
    for (int i = 0; i < 16; i++)
        f[i] = (float)m[i];
    glMultMatrixf(f);
}

void GLAPIENTRY glPushMatrix(void)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE0(OP_PUSH_MATRIX);
    OUTSIDE_BEGIN();
    struct gl_matrix_stack *s = c->cur_stack;
    if (s->depth + 1 >= s->max) {
        gl_error(c, GL_STACK_OVERFLOW);
        return;
    }
    memcpy(s->m[s->depth + 1], s->m[s->depth], 16 * sizeof(float));
    s->depth++;
}

void GLAPIENTRY glPopMatrix(void)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE0(OP_POP_MATRIX);
    OUTSIDE_BEGIN();
    struct gl_matrix_stack *s = c->cur_stack;
    if (s->depth == 0) {
        gl_error(c, GL_STACK_UNDERFLOW);
        return;
    }
    s->depth--;
    changed(c);
}

void GLAPIENTRY glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_TRANSLATE, AF(x), AF(y), AF(z));
    OUTSIDE_BEGIN();
    float m[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, x,y,z,1 };
    mult(c, m);
}

void GLAPIENTRY glTranslated(GLdouble x, GLdouble y, GLdouble z)
{
    glTranslatef((float)x, (float)y, (float)z);
}

void GLAPIENTRY glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_SCALE, AF(x), AF(y), AF(z));
    OUTSIDE_BEGIN();
    float m[16] = { x,0,0,0, 0,y,0,0, 0,0,z,0, 0,0,0,1 };
    mult(c, m);
}

void GLAPIENTRY glScaled(GLdouble x, GLdouble y, GLdouble z)
{
    glScalef((float)x, (float)y, (float)z);
}

/* A rotation by `angle` degrees about the axis (x, y, z), counter-
   clockwise looking down the axis towards the origin. */
void GLAPIENTRY glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_ROTATE, AF(angle), AF(x), AF(y), AF(z));
    OUTSIDE_BEGIN();
    float len = sqrtf(x * x + y * y + z * z);
    if (len == 0.0f)
        return;
    x /= len; y /= len; z /= len;
    float a = angle * (float)M_PI / 180.0f;
    float s = sinf(a), co = cosf(a), t = 1.0f - co;
    float m[16] = {
        x * x * t + co,     y * x * t + z * s,  x * z * t - y * s,  0,
        x * y * t - z * s,  y * y * t + co,     y * z * t + x * s,  0,
        x * z * t + y * s,  y * z * t - x * s,  z * z * t + co,     0,
        0, 0, 0, 1 };
    mult(c, m);
}

void GLAPIENTRY glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z)
{
    glRotatef((float)angle, (float)x, (float)y, (float)z);
}

void GLAPIENTRY glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_FRUSTUM, AD(l), AD(r), AD(b), AD(t), AD(n), AD(f));
    OUTSIDE_BEGIN();
    if (n <= 0 || f <= 0 || l == r || b == t || n == f) {
        gl_error(c, GL_INVALID_VALUE);
        return;
    }
    float m[16] = {
        (float)(2 * n / (r - l)), 0, 0, 0,
        0, (float)(2 * n / (t - b)), 0, 0,
        (float)((r + l) / (r - l)), (float)((t + b) / (t - b)), (float)(-(f + n) / (f - n)), -1,
        0, 0, (float)(-2 * f * n / (f - n)), 0 };
    mult(c, m);
}

void GLAPIENTRY glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_ORTHO, AD(l), AD(r), AD(b), AD(t), AD(n), AD(f));
    OUTSIDE_BEGIN();
    if (l == r || b == t || n == f) {
        gl_error(c, GL_INVALID_VALUE);
        return;
    }
    float m[16] = {
        (float)(2 / (r - l)), 0, 0, 0,
        0, (float)(2 / (t - b)), 0, 0,
        0, 0, (float)(-2 / (f - n)), 0,
        (float)(-(r + l) / (r - l)), (float)(-(t + b) / (t - b)), (float)(-(f + n) / (f - n)), 1 };
    mult(c, m);
}
