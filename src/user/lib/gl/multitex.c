/*
 * GL_ARB_multitexture: several textures on one primitive.
 *
 * There are LGL_MAX_TEXTURE_UNITS texture units. Each has its own texture
 * bindings, enables (GL_TEXTURE_1D/2D, GL_TEXTURE_GEN_*), environment,
 * coordinate generation, texture matrix stack, current texture coordinate
 * and coordinate array. glActiveTextureARB chooses the unit every texture
 * call changes (TU(c)); glClientActiveTextureARB the unit whose coordinate
 * array glTexCoordPointer and GL_TEXTURE_COORD_ARRAY mean. A fragment goes
 * through the units in order, 0 first: each one's environment combines its
 * texel with what the unit before made (fragment.c, gl_fragment).
 *
 * The GL 1.3 core names (glActiveTexture, glMultiTexCoord2f, ...) are the
 * same functions; both are here.
 */
#include "gl_internal.h"

/* GL_TEXTUREi_ARB -> i, or -1. */
static int unit_of(GLenum texture)
{
    int u = (int)texture - GL_TEXTURE0_ARB;
    return u >= 0 && u < LGL_MAX_TEXTURE_UNITS ? u : -1;
}

void GLAPIENTRY glActiveTextureARB(GLenum texture)
{
    GET_CONTEXT();
    LIST_SAVE(OP_ACTIVE_TEXTURE, AE(texture));
    int u = unit_of(texture);
    if (u < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    c->active_unit = u;
    if (c->matrix_mode == GL_TEXTURE)       /* the texture matrix is the unit's */
        c->cur_stack = &TU(c)->matrix;
}

void GLAPIENTRY glClientActiveTextureARB(GLenum texture)
{
    GET_CONTEXT();
    /* Client state: never put in a display list. */
    int u = unit_of(texture);
    if (u < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    c->client_unit = u;
}

/* Unit u's current texture coordinate (all of glMultiTexCoord). */
static void multi4(GLenum target, float s, float t, float r, float q)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_MULTI_TEXCOORD, AE(target), AF(s), AF(t), AF(r), AF(q));
    int u = unit_of(target);
    if (u < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    float *tc = c->unit[u].cur_tex;
    tc[0] = s;
    tc[1] = t;
    tc[2] = r;
    tc[3] = q;
}

void GLAPIENTRY glActiveTexture(GLenum texture) { glActiveTextureARB(texture); }
void GLAPIENTRY glClientActiveTexture(GLenum texture) { glClientActiveTextureARB(texture); }

/* glMultiTexCoord{1,2,3,4}{s,i,f,d}[v], each under its GL 1.3 name and its
   ARB name. */
#define MTC(name, T, args, s, t, r, q) \
    void GLAPIENTRY name args { multi4(target, (float)(s), (float)(t), (float)(r), (float)(q)); } \
    void GLAPIENTRY name##ARB args { multi4(target, (float)(s), (float)(t), (float)(r), (float)(q)); }
#define MTC_TYPE(suffix, T) \
    MTC(glMultiTexCoord1##suffix, T, (GLenum target, T s), s, 0, 0, 1) \
    MTC(glMultiTexCoord2##suffix, T, (GLenum target, T s, T t), s, t, 0, 1) \
    MTC(glMultiTexCoord3##suffix, T, (GLenum target, T s, T t, T r), s, t, r, 1) \
    MTC(glMultiTexCoord4##suffix, T, (GLenum target, T s, T t, T r, T q), s, t, r, q) \
    MTC(glMultiTexCoord1##suffix##v, T, (GLenum target, const T *v), v[0], 0, 0, 1) \
    MTC(glMultiTexCoord2##suffix##v, T, (GLenum target, const T *v), v[0], v[1], 0, 1) \
    MTC(glMultiTexCoord3##suffix##v, T, (GLenum target, const T *v), v[0], v[1], v[2], 1) \
    MTC(glMultiTexCoord4##suffix##v, T, (GLenum target, const T *v), v[0], v[1], v[2], v[3])

MTC_TYPE(s, GLshort)
MTC_TYPE(i, GLint)
MTC_TYPE(f, GLfloat)
MTC_TYPE(d, GLdouble)
