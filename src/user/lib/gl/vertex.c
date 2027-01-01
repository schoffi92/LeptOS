/*
 * Vertices: the current colour, normal, texture coordinate and edge flag;
 * glVertex and glBegin/glEnd; the vertex arrays (glDrawArrays,
 * glDrawElements); and primitive assembly, which turns a list of vertices
 * into points, lines and triangles for clip.c.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

/* ---- the per-vertex transform ------------------------------------------ */

static int is_identity(const float *m)
{
    static const float id[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    return !memcmp(m, id, sizeof id);
}

/* A vertex at object position pos, with the current attributes. */
void gl_transform_vertex(gl_context *c, const float pos[4], struct gl_vertex *v)
{
    gl_update_mvp(c);
    gl_mat_transform(v->eye, c->modelview.m[c->modelview.depth], pos);
    gl_mat_transform(v->clip, c->projection.m[c->projection.depth], v->eye);

    if (c->lighting) {
        gl_light_vertex(c, v);
    } else {
        /* Colours are held to 0..1 here, lit or not (GL 1.1, 2.13.6). */
        for (int k = 0; k < 4; k++)
            v->attr[A_R + k] = v->back[k] = gl_clampf(c->cur_color[k]);
    }

    /* Texture coordinates, of each unit in use: generated (glTexGen)
       where asked, then through the unit's texture matrix. */
    int units = gl_units_used(c);
    float n[3] = { 0, 0, 1 };
    int have_n = 0;
    for (int u = 0; u < units; u++) {
        const struct gl_texunit *tu = &c->unit[u];
        const struct gl_texgen *g = tu->texgen;
        float tex[4];
        memcpy(tex, tu->cur_tex, sizeof tex);
        if (g[0].on || g[1].on || g[2].on || g[3].on) {
            if (!have_n && (g[0].mode == GL_SPHERE_MAP || g[1].mode == GL_SPHERE_MAP)) {
                gl_eye_normal(c, n);
                have_n = 1;
            }
            gl_texgen(c, u, pos, v->eye, n, tex);
        }
        const float *tm = tu->matrix.m[tu->matrix.depth];
        if (is_identity(tm))
            memcpy(&v->attr[A_TEX(u)], tex, 4 * sizeof(float));
        else
            gl_mat_transform(&v->attr[A_TEX(u)], tm, tex);
    }

    /* The fog distance: how far the vertex is from the eye along the view
       direction (GL allows |z| for the true distance). */
    v->attr[A_FOG] = fabsf(v->eye[2]);

    float w = v->clip[3];
    uint16_t m = 0;
    if (v->clip[0] < -w) m |= 1;
    if (v->clip[0] >  w) m |= 2;
    if (v->clip[1] < -w) m |= 4;
    if (v->clip[1] >  w) m |= 8;
    if (v->clip[2] < -w) m |= 16;
    if (v->clip[2] >  w) m |= 32;
    if (c->user_planes)
        for (int i = 0; i < LGL_MAX_CLIP_PLANES; i++) {
            const float *p = c->user_plane[i];
            if (c->user_plane_on[i] &&
                p[0] * v->eye[0] + p[1] * v->eye[1] + p[2] * v->eye[2] + p[3] * v->eye[3] < 0.0f)
                m |= (uint16_t)(64u << i);
        }
    v->clipmask = m;
    v->edge = c->cur_edge;
}

/* ---- primitive assembly ------------------------------------------------ */

static int valid_mode(GLenum mode)
{
    return mode <= GL_POLYGON;      /* GL_POINTS (0) .. GL_POLYGON (9) */
}

/* A triangle of a polygon split into a fan: the edges from v[0] and to
   v[0] are polygon boundaries only at the ends of the fan. */
static void fan(gl_context *c, struct gl_vertex *v, int n, const struct gl_vertex *provoking)
{
    for (int i = 1; i + 1 < n; i++) {
        unsigned edges = 0;
        if (i == 1 && v[0].edge) edges |= 1;            /* v0 -> v1 */
        if (v[i].edge) edges |= 2;                      /* vi -> vi+1 */
        if (i + 2 == n && v[i + 1].edge) edges |= 4;    /* vlast -> v0 */
        gl_clip_triangle(c, &v[0], &v[i], &v[i + 1], provoking, edges);
    }
}

void gl_draw_vertices(gl_context *c, GLenum mode, struct gl_vertex *v, int n)
{
    c->stipple_counter = 0;     /* the line stipple restarts with each glBegin */
    switch (mode) {
    case GL_POINTS:
        for (int i = 0; i < n; i++)
            gl_clip_point(c, &v[i]);
        break;
    case GL_LINES:
        for (int i = 0; i + 1 < n; i += 2) {
            c->stipple_counter = 0;     /* and with each separate line */
            gl_clip_line(c, &v[i], &v[i + 1], &v[i + 1]);
        }
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (int i = 0; i + 1 < n; i++)
            gl_clip_line(c, &v[i], &v[i + 1], &v[i + 1]);
        if (mode == GL_LINE_LOOP && n >= 2)
            gl_clip_line(c, &v[n - 1], &v[0], &v[0]);
        break;
    case GL_TRIANGLES:
        for (int i = 0; i + 2 < n; i += 3) {
            unsigned edges = (v[i].edge ? 1 : 0) | (v[i + 1].edge ? 2 : 0) | (v[i + 2].edge ? 4 : 0);
            gl_clip_triangle(c, &v[i], &v[i + 1], &v[i + 2], &v[i + 2], edges);
        }
        break;
    case GL_TRIANGLE_STRIP:
        /* Every other triangle is reversed, so all of them wind the same
           way. In strips and fans every edge is drawn: edge flags apply
           only to independent triangles, quads and polygons. */
        for (int i = 0; i + 2 < n; i++) {
            if (i & 1)
                gl_clip_triangle(c, &v[i + 1], &v[i], &v[i + 2], &v[i + 2], 7);
            else
                gl_clip_triangle(c, &v[i], &v[i + 1], &v[i + 2], &v[i + 2], 7);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (int i = 1; i + 1 < n; i++)
            gl_clip_triangle(c, &v[0], &v[i], &v[i + 1], &v[i + 1], 7);
        break;
    case GL_QUADS:
        for (int i = 0; i + 3 < n; i += 4)
            fan(c, &v[i], 4, &v[i + 3]);
        break;
    case GL_QUAD_STRIP:
        for (int i = 0; i + 3 < n; i += 2) {
            /* The quad's corners in order around it: 0 1 3 2. */
            struct gl_vertex q[4] = { v[i], v[i + 1], v[i + 3], v[i + 2] };
            for (int k = 0; k < 4; k++)
                q[k].edge = 1;
            fan(c, q, 4, &v[i + 3]);
        }
        break;
    case GL_POLYGON:
        if (n >= 3)
            fan(c, v, n, &v[0]);
        break;
    }
}

/* ---- glBegin, glVertex, glEnd ------------------------------------------ */

void GLAPIENTRY glBegin(GLenum mode)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_BEGIN, AE(mode));
    if (c->in_begin) {
        gl_error(c, GL_INVALID_OPERATION);
        return;
    }
    if (!valid_mode(mode)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->in_begin = 1;
    c->prim = mode;
    c->nverts = 0;
}

void GLAPIENTRY glEnd(void)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE0(OP_END);
    if (!c->in_begin) {
        gl_error(c, GL_INVALID_OPERATION);
        return;
    }
    c->in_begin = 0;
    gl_draw_vertices(c, c->prim, c->verts, c->nverts);
    c->nverts = 0;
}

/* Room for one more vertex in c->verts; NULL without memory. */
static struct gl_vertex *new_vertex(gl_context *c)
{
    if (c->nverts == c->cap_verts) {
        int cap = c->cap_verts ? c->cap_verts * 2 : 256;
        struct gl_vertex *v = realloc(c->verts, (size_t)cap * sizeof *v);
        if (!v) {
            gl_error(c, GL_OUT_OF_MEMORY);
            return NULL;
        }
        c->verts = v;
        c->cap_verts = cap;
    }
    return &c->verts[c->nverts++];
}

void gl_emit_vertex(gl_context *c, const float pos[4])
{
    if (!c->in_begin)
        return;         /* a vertex outside glBegin/glEnd does nothing */
    struct gl_vertex *v = new_vertex(c);
    if (v)
        gl_transform_vertex(c, pos, v);
}

static void vertex4(float x, float y, float z, float w)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_VERTEX, AF(x), AF(y), AF(z), AF(w));
    float p[4] = { x, y, z, w };
    gl_emit_vertex(c, p);
}

void GLAPIENTRY glVertex2d(GLdouble x, GLdouble y) { vertex4((float)x, (float)y, 0, 1); }
void GLAPIENTRY glVertex2f(GLfloat x, GLfloat y) { vertex4(x, y, 0, 1); }
void GLAPIENTRY glVertex2i(GLint x, GLint y) { vertex4((float)x, (float)y, 0, 1); }
void GLAPIENTRY glVertex2s(GLshort x, GLshort y) { vertex4(x, y, 0, 1); }
void GLAPIENTRY glVertex3d(GLdouble x, GLdouble y, GLdouble z) { vertex4((float)x, (float)y, (float)z, 1); }
void GLAPIENTRY glVertex3f(GLfloat x, GLfloat y, GLfloat z) { vertex4(x, y, z, 1); }
void GLAPIENTRY glVertex3i(GLint x, GLint y, GLint z) { vertex4((float)x, (float)y, (float)z, 1); }
void GLAPIENTRY glVertex3s(GLshort x, GLshort y, GLshort z) { vertex4(x, y, z, 1); }
void GLAPIENTRY glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { vertex4((float)x, (float)y, (float)z, (float)w); }
void GLAPIENTRY glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { vertex4(x, y, z, w); }
void GLAPIENTRY glVertex4i(GLint x, GLint y, GLint z, GLint w) { vertex4((float)x, (float)y, (float)z, (float)w); }
void GLAPIENTRY glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w) { vertex4(x, y, z, w); }
void GLAPIENTRY glVertex2dv(const GLdouble *v) { vertex4((float)v[0], (float)v[1], 0, 1); }
void GLAPIENTRY glVertex2fv(const GLfloat *v) { vertex4(v[0], v[1], 0, 1); }
void GLAPIENTRY glVertex2iv(const GLint *v) { vertex4((float)v[0], (float)v[1], 0, 1); }
void GLAPIENTRY glVertex2sv(const GLshort *v) { vertex4(v[0], v[1], 0, 1); }
void GLAPIENTRY glVertex3dv(const GLdouble *v) { vertex4((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glVertex3fv(const GLfloat *v) { vertex4(v[0], v[1], v[2], 1); }
void GLAPIENTRY glVertex3iv(const GLint *v) { vertex4((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glVertex3sv(const GLshort *v) { vertex4(v[0], v[1], v[2], 1); }
void GLAPIENTRY glVertex4dv(const GLdouble *v) { vertex4((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glVertex4fv(const GLfloat *v) { vertex4(v[0], v[1], v[2], v[3]); }
void GLAPIENTRY glVertex4iv(const GLint *v) { vertex4((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glVertex4sv(const GLshort *v) { vertex4(v[0], v[1], v[2], v[3]); }

/* ---- the current colour ------------------------------------------------ */

/* Integer colour components map to [0, 1] (unsigned) or [-1, 1] (signed):
   unsigned c / (2^b - 1); signed (2c + 1) / (2^b - 1). */
#define UB(x) ((float)(x) / 255.0f)
#define US(x) ((float)(x) / 65535.0f)
#define UI(x) ((float)((double)(x) / 4294967295.0))
#define SB(x) ((2.0f * (x) + 1.0f) / 255.0f)
#define SS(x) ((2.0f * (x) + 1.0f) / 65535.0f)
#define SI(x) ((float)((2.0 * (x) + 1.0) / 4294967295.0))

static void color4(float r, float g, float b, float a)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_COLOR, AF(r), AF(g), AF(b), AF(a));
    c->cur_color[0] = r;
    c->cur_color[1] = g;
    c->cur_color[2] = b;
    c->cur_color[3] = a;
    gl_color_material_update(c);
}

void GLAPIENTRY glColor3b(GLbyte r, GLbyte g, GLbyte b) { color4(SB(r), SB(g), SB(b), 1); }
void GLAPIENTRY glColor3d(GLdouble r, GLdouble g, GLdouble b) { color4((float)r, (float)g, (float)b, 1); }
void GLAPIENTRY glColor3f(GLfloat r, GLfloat g, GLfloat b) { color4(r, g, b, 1); }
void GLAPIENTRY glColor3i(GLint r, GLint g, GLint b) { color4(SI(r), SI(g), SI(b), 1); }
void GLAPIENTRY glColor3s(GLshort r, GLshort g, GLshort b) { color4(SS(r), SS(g), SS(b), 1); }
void GLAPIENTRY glColor3ub(GLubyte r, GLubyte g, GLubyte b) { color4(UB(r), UB(g), UB(b), 1); }
void GLAPIENTRY glColor3ui(GLuint r, GLuint g, GLuint b) { color4(UI(r), UI(g), UI(b), 1); }
void GLAPIENTRY glColor3us(GLushort r, GLushort g, GLushort b) { color4(US(r), US(g), US(b), 1); }
void GLAPIENTRY glColor4b(GLbyte r, GLbyte g, GLbyte b, GLbyte a) { color4(SB(r), SB(g), SB(b), SB(a)); }
void GLAPIENTRY glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) { color4((float)r, (float)g, (float)b, (float)a); }
void GLAPIENTRY glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { color4(r, g, b, a); }
void GLAPIENTRY glColor4i(GLint r, GLint g, GLint b, GLint a) { color4(SI(r), SI(g), SI(b), SI(a)); }
void GLAPIENTRY glColor4s(GLshort r, GLshort g, GLshort b, GLshort a) { color4(SS(r), SS(g), SS(b), SS(a)); }
void GLAPIENTRY glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) { color4(UB(r), UB(g), UB(b), UB(a)); }
void GLAPIENTRY glColor4ui(GLuint r, GLuint g, GLuint b, GLuint a) { color4(UI(r), UI(g), UI(b), UI(a)); }
void GLAPIENTRY glColor4us(GLushort r, GLushort g, GLushort b, GLushort a) { color4(US(r), US(g), US(b), US(a)); }
void GLAPIENTRY glColor3bv(const GLbyte *v) { color4(SB(v[0]), SB(v[1]), SB(v[2]), 1); }
void GLAPIENTRY glColor3dv(const GLdouble *v) { color4((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glColor3fv(const GLfloat *v) { color4(v[0], v[1], v[2], 1); }
void GLAPIENTRY glColor3iv(const GLint *v) { color4(SI(v[0]), SI(v[1]), SI(v[2]), 1); }
void GLAPIENTRY glColor3sv(const GLshort *v) { color4(SS(v[0]), SS(v[1]), SS(v[2]), 1); }
void GLAPIENTRY glColor3ubv(const GLubyte *v) { color4(UB(v[0]), UB(v[1]), UB(v[2]), 1); }
void GLAPIENTRY glColor3uiv(const GLuint *v) { color4(UI(v[0]), UI(v[1]), UI(v[2]), 1); }
void GLAPIENTRY glColor3usv(const GLushort *v) { color4(US(v[0]), US(v[1]), US(v[2]), 1); }
void GLAPIENTRY glColor4bv(const GLbyte *v) { color4(SB(v[0]), SB(v[1]), SB(v[2]), SB(v[3])); }
void GLAPIENTRY glColor4dv(const GLdouble *v) { color4((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glColor4fv(const GLfloat *v) { color4(v[0], v[1], v[2], v[3]); }
void GLAPIENTRY glColor4iv(const GLint *v) { color4(SI(v[0]), SI(v[1]), SI(v[2]), SI(v[3])); }
void GLAPIENTRY glColor4sv(const GLshort *v) { color4(SS(v[0]), SS(v[1]), SS(v[2]), SS(v[3])); }
void GLAPIENTRY glColor4ubv(const GLubyte *v) { color4(UB(v[0]), UB(v[1]), UB(v[2]), UB(v[3])); }
void GLAPIENTRY glColor4uiv(const GLuint *v) { color4(UI(v[0]), UI(v[1]), UI(v[2]), UI(v[3])); }
void GLAPIENTRY glColor4usv(const GLushort *v) { color4(US(v[0]), US(v[1]), US(v[2]), US(v[3])); }

/* ---- the current normal ------------------------------------------------ */

static void normal3(float x, float y, float z)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_NORMAL, AF(x), AF(y), AF(z));
    c->cur_normal[0] = x;
    c->cur_normal[1] = y;
    c->cur_normal[2] = z;
}

void GLAPIENTRY glNormal3b(GLbyte x, GLbyte y, GLbyte z) { normal3(SB(x), SB(y), SB(z)); }
void GLAPIENTRY glNormal3d(GLdouble x, GLdouble y, GLdouble z) { normal3((float)x, (float)y, (float)z); }
void GLAPIENTRY glNormal3f(GLfloat x, GLfloat y, GLfloat z) { normal3(x, y, z); }
void GLAPIENTRY glNormal3i(GLint x, GLint y, GLint z) { normal3(SI(x), SI(y), SI(z)); }
void GLAPIENTRY glNormal3s(GLshort x, GLshort y, GLshort z) { normal3(SS(x), SS(y), SS(z)); }
void GLAPIENTRY glNormal3bv(const GLbyte *v) { normal3(SB(v[0]), SB(v[1]), SB(v[2])); }
void GLAPIENTRY glNormal3dv(const GLdouble *v) { normal3((float)v[0], (float)v[1], (float)v[2]); }
void GLAPIENTRY glNormal3fv(const GLfloat *v) { normal3(v[0], v[1], v[2]); }
void GLAPIENTRY glNormal3iv(const GLint *v) { normal3(SI(v[0]), SI(v[1]), SI(v[2])); }
void GLAPIENTRY glNormal3sv(const GLshort *v) { normal3(SS(v[0]), SS(v[1]), SS(v[2])); }

/* ---- the current texture coordinate ------------------------------------ */

static void tex4(float s, float t, float r, float q)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_TEXCOORD, AF(s), AF(t), AF(r), AF(q));
    float *tc = c->unit[0].cur_tex;     /* glTexCoord: unit 0's, whichever is active */
    tc[0] = s;
    tc[1] = t;
    tc[2] = r;
    tc[3] = q;
}

void GLAPIENTRY glTexCoord1d(GLdouble s) { tex4((float)s, 0, 0, 1); }
void GLAPIENTRY glTexCoord1f(GLfloat s) { tex4(s, 0, 0, 1); }
void GLAPIENTRY glTexCoord1i(GLint s) { tex4((float)s, 0, 0, 1); }
void GLAPIENTRY glTexCoord1s(GLshort s) { tex4(s, 0, 0, 1); }
void GLAPIENTRY glTexCoord2d(GLdouble s, GLdouble t) { tex4((float)s, (float)t, 0, 1); }
void GLAPIENTRY glTexCoord2f(GLfloat s, GLfloat t) { tex4(s, t, 0, 1); }
void GLAPIENTRY glTexCoord2i(GLint s, GLint t) { tex4((float)s, (float)t, 0, 1); }
void GLAPIENTRY glTexCoord2s(GLshort s, GLshort t) { tex4(s, t, 0, 1); }
void GLAPIENTRY glTexCoord3d(GLdouble s, GLdouble t, GLdouble r) { tex4((float)s, (float)t, (float)r, 1); }
void GLAPIENTRY glTexCoord3f(GLfloat s, GLfloat t, GLfloat r) { tex4(s, t, r, 1); }
void GLAPIENTRY glTexCoord3i(GLint s, GLint t, GLint r) { tex4((float)s, (float)t, (float)r, 1); }
void GLAPIENTRY glTexCoord3s(GLshort s, GLshort t, GLshort r) { tex4(s, t, r, 1); }
void GLAPIENTRY glTexCoord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q) { tex4((float)s, (float)t, (float)r, (float)q); }
void GLAPIENTRY glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q) { tex4(s, t, r, q); }
void GLAPIENTRY glTexCoord4i(GLint s, GLint t, GLint r, GLint q) { tex4((float)s, (float)t, (float)r, (float)q); }
void GLAPIENTRY glTexCoord4s(GLshort s, GLshort t, GLshort r, GLshort q) { tex4(s, t, r, q); }
void GLAPIENTRY glTexCoord1dv(const GLdouble *v) { tex4((float)v[0], 0, 0, 1); }
void GLAPIENTRY glTexCoord1fv(const GLfloat *v) { tex4(v[0], 0, 0, 1); }
void GLAPIENTRY glTexCoord1iv(const GLint *v) { tex4((float)v[0], 0, 0, 1); }
void GLAPIENTRY glTexCoord1sv(const GLshort *v) { tex4(v[0], 0, 0, 1); }
void GLAPIENTRY glTexCoord2dv(const GLdouble *v) { tex4((float)v[0], (float)v[1], 0, 1); }
void GLAPIENTRY glTexCoord2fv(const GLfloat *v) { tex4(v[0], v[1], 0, 1); }
void GLAPIENTRY glTexCoord2iv(const GLint *v) { tex4((float)v[0], (float)v[1], 0, 1); }
void GLAPIENTRY glTexCoord2sv(const GLshort *v) { tex4(v[0], v[1], 0, 1); }
void GLAPIENTRY glTexCoord3dv(const GLdouble *v) { tex4((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glTexCoord3fv(const GLfloat *v) { tex4(v[0], v[1], v[2], 1); }
void GLAPIENTRY glTexCoord3iv(const GLint *v) { tex4((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glTexCoord3sv(const GLshort *v) { tex4(v[0], v[1], v[2], 1); }
void GLAPIENTRY glTexCoord4dv(const GLdouble *v) { tex4((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glTexCoord4fv(const GLfloat *v) { tex4(v[0], v[1], v[2], v[3]); }
void GLAPIENTRY glTexCoord4iv(const GLint *v) { tex4((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glTexCoord4sv(const GLshort *v) { tex4(v[0], v[1], v[2], v[3]); }

/* glIndex: the colour index, kept but unused (RGBA mode only). */
static void index1(float i)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_INDEX, AF(i));
    c->cur_index = i;
}

void GLAPIENTRY glIndexd(GLdouble i) { index1((float)i); }
void GLAPIENTRY glIndexf(GLfloat i) { index1(i); }
void GLAPIENTRY glIndexi(GLint i) { index1((float)i); }
void GLAPIENTRY glIndexs(GLshort i) { index1(i); }
void GLAPIENTRY glIndexub(GLubyte i) { index1(i); }
void GLAPIENTRY glIndexdv(const GLdouble *i) { index1((float)*i); }
void GLAPIENTRY glIndexfv(const GLfloat *i) { index1(*i); }
void GLAPIENTRY glIndexiv(const GLint *i) { index1((float)*i); }
void GLAPIENTRY glIndexsv(const GLshort *i) { index1(*i); }
void GLAPIENTRY glIndexubv(const GLubyte *i) { index1(*i); }

/* glRect: a rectangle in the z = 0 plane, as the polygon (x1, y1),
   (x2, y1), (x2, y2), (x1, y2): counter-clockwise when x1 < x2, y1 < y2. */
static void rect(float x1, float y1, float x2, float y2)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    glBegin(GL_POLYGON);
    glVertex2f(x1, y1);
    glVertex2f(x2, y1);
    glVertex2f(x2, y2);
    glVertex2f(x1, y2);
    glEnd();
}

void GLAPIENTRY glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2) { rect((float)x1, (float)y1, (float)x2, (float)y2); }
void GLAPIENTRY glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2) { rect(x1, y1, x2, y2); }
void GLAPIENTRY glRecti(GLint x1, GLint y1, GLint x2, GLint y2) { rect((float)x1, (float)y1, (float)x2, (float)y2); }
void GLAPIENTRY glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2) { rect(x1, y1, x2, y2); }
void GLAPIENTRY glRectdv(const GLdouble *a, const GLdouble *b) { rect((float)a[0], (float)a[1], (float)b[0], (float)b[1]); }
void GLAPIENTRY glRectfv(const GLfloat *a, const GLfloat *b) { rect(a[0], a[1], b[0], b[1]); }
void GLAPIENTRY glRectiv(const GLint *a, const GLint *b) { rect((float)a[0], (float)a[1], (float)b[0], (float)b[1]); }
void GLAPIENTRY glRectsv(const GLshort *a, const GLshort *b) { rect(a[0], a[1], b[0], b[1]); }

void GLAPIENTRY glEdgeFlag(GLboolean flag)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_EDGE_FLAG, AU(flag));
    c->cur_edge = flag ? GL_TRUE : GL_FALSE;
}

void GLAPIENTRY glEdgeFlagv(const GLboolean *flag)
{
    glEdgeFlag(*flag);
}

/* ---- vertex arrays ----------------------------------------------------- */

static int type_size(GLenum type)
{
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE:   return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    }
    return 0;
}

static void set_array(struct gl_array *a, GLint size, GLenum type, GLsizei stride, const void *ptr)
{
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->ptr = ptr;
}

void GLAPIENTRY glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    GET_VERTEX_CONTEXT();
    if (size < 2 || size > 4 || stride < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (type != GL_SHORT && type != GL_INT && type != GL_FLOAT && type != GL_DOUBLE) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->va_vertex, size, type, stride, ptr);
}

void GLAPIENTRY glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    GET_VERTEX_CONTEXT();
    if (size < 3 || size > 4 || stride < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!type_size(type)) { gl_error(c, GL_INVALID_ENUM); return; }
    set_array(&c->va_color, size, type, stride, ptr);
}

void GLAPIENTRY glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    GET_VERTEX_CONTEXT();
    if (stride < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (type != GL_BYTE && type != GL_SHORT && type != GL_INT && type != GL_FLOAT && type != GL_DOUBLE) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->va_normal, 3, type, stride, ptr);
}

void GLAPIENTRY glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr)
{
    GET_VERTEX_CONTEXT();
    if (size < 1 || size > 4 || stride < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (type != GL_SHORT && type != GL_INT && type != GL_FLOAT && type != GL_DOUBLE) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->va_tex[c->client_unit], size, type, stride, ptr);
}

void GLAPIENTRY glEdgeFlagPointer(GLsizei stride, const GLvoid *ptr)
{
    GET_VERTEX_CONTEXT();
    if (stride < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    set_array(&c->va_edge, 1, GL_UNSIGNED_BYTE, stride, ptr);
}

void GLAPIENTRY glIndexPointer(GLenum type, GLsizei stride, const GLvoid *ptr)
{
    GET_VERTEX_CONTEXT();
    (void)type; (void)ptr;
    if (stride < 0)
        gl_error(c, GL_INVALID_VALUE);
    /* Colour-index mode does not exist here: nothing reads it. */
}

static struct gl_array *client_array(gl_context *c, GLenum cap)
{
    switch (cap) {
    case GL_VERTEX_ARRAY:        return &c->va_vertex;
    case GL_COLOR_ARRAY:         return &c->va_color;
    case GL_NORMAL_ARRAY:        return &c->va_normal;
    case GL_TEXTURE_COORD_ARRAY: return &c->va_tex[c->client_unit];
    case GL_EDGE_FLAG_ARRAY:     return &c->va_edge;
    }
    return NULL;
}

void GLAPIENTRY glEnableClientState(GLenum cap)
{
    GET_VERTEX_CONTEXT();
    struct gl_array *a = client_array(c, cap);
    if (a) a->enabled = GL_TRUE;
    else if (cap != GL_INDEX_ARRAY) gl_error(c, GL_INVALID_ENUM);
}

void GLAPIENTRY glDisableClientState(GLenum cap)
{
    GET_VERTEX_CONTEXT();
    struct gl_array *a = client_array(c, cap);
    if (a) a->enabled = GL_FALSE;
    else if (cap != GL_INDEX_ARRAY) gl_error(c, GL_INVALID_ENUM);
}

void GLAPIENTRY glGetPointerv(GLenum pname, GLvoid **params)
{
    GET_VERTEX_CONTEXT();
    switch (pname) {
    case GL_VERTEX_ARRAY_POINTER:        *params = (GLvoid *)c->va_vertex.ptr; break;
    case GL_COLOR_ARRAY_POINTER:         *params = (GLvoid *)c->va_color.ptr; break;
    case GL_NORMAL_ARRAY_POINTER:        *params = (GLvoid *)c->va_normal.ptr; break;
    case GL_TEXTURE_COORD_ARRAY_POINTER: *params = (GLvoid *)c->va_tex[c->client_unit].ptr; break;
    case GL_EDGE_FLAG_ARRAY_POINTER:     *params = (GLvoid *)c->va_edge.ptr; break;
    case GL_INDEX_ARRAY_POINTER:         *params = NULL; break;
    case GL_SELECTION_BUFFER_POINTER:    *params = c->select_buf; break;
    case GL_FEEDBACK_BUFFER_POINTER:     *params = c->fb_buf; break;
    default: gl_error(c, GL_INVALID_ENUM);
    }
}

/* Element i of an array, as floats: integers as they are (positions,
   texture coordinates), or normalized (`norm`: colours, normals). */
static void fetch(const struct gl_array *a, int i, float *out, int norm)
{
    int stride = a->stride ? a->stride : a->size * type_size(a->type);
    const uint8_t *p = (const uint8_t *)a->ptr + (size_t)i * stride;
    for (int k = 0; k < a->size; k++) {
        float f;
        switch (a->type) {
        case GL_BYTE:           { GLbyte v; memcpy(&v, p + k, 1); f = norm ? SB(v) : v; break; }
        case GL_UNSIGNED_BYTE:  f = norm ? UB(p[k]) : p[k]; break;
        case GL_SHORT:          { GLshort v; memcpy(&v, p + 2 * k, 2); f = norm ? SS(v) : v; break; }
        case GL_UNSIGNED_SHORT: { GLushort v; memcpy(&v, p + 2 * k, 2); f = norm ? US(v) : v; break; }
        case GL_INT:            { GLint v; memcpy(&v, p + 4 * k, 4); f = norm ? SI(v) : (float)v; break; }
        case GL_UNSIGNED_INT:   { GLuint v; memcpy(&v, p + 4 * k, 4); f = norm ? UI(v) : (float)v; break; }
        case GL_FLOAT:          memcpy(&f, p + 4 * k, 4); break;
        case GL_DOUBLE:         { double d; memcpy(&d, p + 8 * k, 8); f = (float)d; break; }
        default:                f = 0;
        }
        out[k] = f;
    }
}

/* Array element i: its attributes become current; then, if the vertex
   array is on, a vertex. (glArrayElement, and each element glDrawArrays
   and glDrawElements draw.) */
static void array_element(gl_context *c, int i)
{
    if (c->list_mode) {
        /* In a display list: the immediate-mode calls it amounts to, with
           the values the arrays hold now. */
        if (c->va_edge.enabled) {
            const uint8_t *p = (const uint8_t *)c->va_edge.ptr + (size_t)i * (c->va_edge.stride ? c->va_edge.stride : 1);
            glEdgeFlag(*p ? GL_TRUE : GL_FALSE);
        }
        float v[4];
        for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
            if (c->va_tex[u].enabled) {
                v[0] = v[1] = v[2] = 0;
                v[3] = 1;
                fetch(&c->va_tex[u], i, v, 0);
                glMultiTexCoord4fvARB(GL_TEXTURE0_ARB + u, v);
            }
        }
        v[0] = v[1] = v[2] = 0;
        v[3] = 1;
        if (c->va_normal.enabled) {
            fetch(&c->va_normal, i, v, 1);
            glNormal3fv(v);
        }
        if (c->va_color.enabled) {
            float col[4] = { 0, 0, 0, 1 };
            fetch(&c->va_color, i, col, 1);
            glColor4fv(col);
        }
        if (c->va_vertex.enabled) {
            float p[4] = { 0, 0, 0, 1 };
            fetch(&c->va_vertex, i, p, 0);
            glVertex4fv(p);
        }
        return;
    }
    if (c->va_edge.enabled) {
        const uint8_t *p = (const uint8_t *)c->va_edge.ptr + (size_t)i * (c->va_edge.stride ? c->va_edge.stride : 1);
        c->cur_edge = *p ? GL_TRUE : GL_FALSE;
    }
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
        if (c->va_tex[u].enabled) {
            float t[4] = { 0, 0, 0, 1 };
            fetch(&c->va_tex[u], i, t, 0);
            memcpy(c->unit[u].cur_tex, t, sizeof t);
        }
    }
    if (c->va_normal.enabled)
        fetch(&c->va_normal, i, c->cur_normal, 1);
    if (c->va_color.enabled) {
        float col[4] = { 0, 0, 0, 1 };
        fetch(&c->va_color, i, col, 1);
        memcpy(c->cur_color, col, sizeof col);
        gl_color_material_update(c);
    }
    if (c->va_vertex.enabled) {
        float p[4] = { 0, 0, 0, 1 };
        fetch(&c->va_vertex, i, p, 0);
        gl_emit_vertex(c, p);
    }
}

void GLAPIENTRY glArrayElement(GLint i)
{
    GET_VERTEX_CONTEXT();
    array_element(c, i);
}

/* glDrawArrays and glDrawElements are glBegin, glArrayElement for each
   element, glEnd. */
static int begin_arrays(gl_context *c, GLenum mode, GLsizei count)
{
    if (c->in_begin) { gl_error(c, GL_INVALID_OPERATION); return 0; }
    if (!valid_mode(mode)) { gl_error(c, GL_INVALID_ENUM); return 0; }
    if (count < 0) { gl_error(c, GL_INVALID_VALUE); return 0; }
    if (!c->va_vertex.enabled || count == 0)
        return 0;
    if (c->list_mode) {         /* recorded as glBegin .. glEnd */
        glBegin(mode);
        return 1;
    }
    c->in_begin = 1;
    c->prim = mode;
    c->nverts = 0;
    return 1;
}

void GLAPIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    GET_VERTEX_CONTEXT();
    if (first < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!begin_arrays(c, mode, count))
        return;
    for (GLsizei i = 0; i < count; i++)
        array_element(c, first + i);
    glEnd();
}

/* GL_EXT_compiled_vertex_array: a promise that arrays first..first+count-1
   will not change until unlocked, so their vertices could be transformed
   once for several draws (Quake 3 draws each surface in several passes).
   Every draw transforms what it draws here: nothing to keep. */
void GLAPIENTRY glLockArraysEXT(GLint first, GLsizei count)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    if (first < 0 || count <= 0)
        gl_error(c, GL_INVALID_VALUE);
}

void GLAPIENTRY glUnlockArraysEXT(void)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
}

void GLAPIENTRY glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    GET_VERTEX_CONTEXT();
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (!begin_arrays(c, mode, count))
        return;
    for (GLsizei i = 0; i < count; i++) {
        int idx;
        if (type == GL_UNSIGNED_BYTE)
            idx = ((const GLubyte *)indices)[i];
        else if (type == GL_UNSIGNED_SHORT)
            idx = ((const GLushort *)indices)[i];
        else
            idx = (int)((const GLuint *)indices)[i];
        array_element(c, idx);
    }
    glEnd();
}

/* The fixed layouts of glInterleavedArrays (table 2.4 of the GL 1.1
   spec): which arrays, their sizes, and where each starts. */
void GLAPIENTRY glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    int et = 0, ec = 0, en = 0;     /* texture, colour, normal arrays on */
    int st = 0, sc = 0, sv = 0;     /* their sizes */
    GLenum tc = GL_FLOAT;           /* colour type */
    int pc = 0, pn = 0, pv = 0;     /* offsets in bytes */
    int s = 0;                      /* the element size */
    const int f = sizeof(GLfloat);
    switch (format) {
    case GL_V2F:             sv = 2; pv = 0; s = 2 * f; break;
    case GL_V3F:             sv = 3; pv = 0; s = 3 * f; break;
    case GL_C4UB_V2F:        ec = 1; sc = 4; tc = GL_UNSIGNED_BYTE; sv = 2; pv = 4; s = 4 + 2 * f; break;
    case GL_C4UB_V3F:        ec = 1; sc = 4; tc = GL_UNSIGNED_BYTE; sv = 3; pv = 4; s = 4 + 3 * f; break;
    case GL_C3F_V3F:         ec = 1; sc = 3; sv = 3; pv = 3 * f; s = 6 * f; break;
    case GL_N3F_V3F:         en = 1; sv = 3; pv = 3 * f; s = 6 * f; break;
    case GL_C4F_N3F_V3F:     ec = 1; sc = 4; en = 1; pn = 4 * f; sv = 3; pv = 7 * f; s = 10 * f; break;
    case GL_T2F_V3F:         et = 1; st = 2; sv = 3; pv = 2 * f; s = 5 * f; break;
    case GL_T4F_V4F:         et = 1; st = 4; sv = 4; pv = 4 * f; s = 8 * f; break;
    case GL_T2F_C4UB_V3F:    et = 1; st = 2; ec = 1; sc = 4; tc = GL_UNSIGNED_BYTE; pc = 2 * f;
                             sv = 3; pv = 4 + 2 * f; s = 4 + 5 * f; break;
    case GL_T2F_C3F_V3F:     et = 1; st = 2; ec = 1; sc = 3; pc = 2 * f; sv = 3; pv = 5 * f; s = 8 * f; break;
    case GL_T2F_N3F_V3F:     et = 1; st = 2; en = 1; pn = 2 * f; sv = 3; pv = 5 * f; s = 8 * f; break;
    case GL_T2F_C4F_N3F_V3F: et = 1; st = 2; ec = 1; sc = 4; pc = 2 * f; en = 1; pn = 6 * f;
                             sv = 3; pv = 9 * f; s = 12 * f; break;
    case GL_T4F_C4F_N3F_V4F: et = 1; st = 4; ec = 1; sc = 4; pc = 4 * f; en = 1; pn = 8 * f;
                             sv = 4; pv = 11 * f; s = 15 * f; break;
    default: gl_error(c, GL_INVALID_ENUM); return;
    }
    if (stride < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (stride == 0)
        stride = s;
    const uint8_t *p = pointer;
    c->va_edge.enabled = GL_FALSE;
    struct gl_array *va_tex = &c->va_tex[c->client_unit];      /* the spec: the client unit's */
    va_tex->enabled = et ? GL_TRUE : GL_FALSE;
    if (et) set_array(va_tex, st, GL_FLOAT, stride, p);
    c->va_color.enabled = ec ? GL_TRUE : GL_FALSE;
    if (ec) set_array(&c->va_color, sc, tc, stride, p + pc);
    c->va_normal.enabled = en ? GL_TRUE : GL_FALSE;
    if (en) set_array(&c->va_normal, 3, GL_FLOAT, stride, p + pn);
    c->va_vertex.enabled = GL_TRUE;
    set_array(&c->va_vertex, sv, GL_FLOAT, stride, p + pv);
}
