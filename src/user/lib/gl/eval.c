/*
 * Evaluators: glMap1/glMap2, glEvalCoord, glMapGrid, glEvalMesh,
 * glEvalPoint, glGetMap.
 *
 * A map is a Bezier curve (glMap1) or surface patch (glMap2): `order`
 * control points per direction, each with k components (a colour, a
 * normal, texture coordinates or a vertex). At parameter u in [u1, u2] it
 * is
 *
 *   P(u) = sum_i B_i(t) R_i,    t = (u - u1) / (u2 - u1)
 *
 * with the Bernstein polynomials B_i of degree order - 1; a patch is the
 * same in u and v. glEvalCoord evaluates every enabled map: the colour,
 * normal, index and texture coordinate it gives are used for the vertex
 * (the vertex map's value), and the current ones are left as they were.
 * With GL_AUTO_NORMAL a patch's normal is the cross product of its
 * partial derivatives.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

enum { M_COLOR, M_INDEX, M_NORMAL, M_TEX1, M_TEX2, M_TEX3, M_TEX4, M_VERTEX3, M_VERTEX4, M_COUNT };

static const int comps[M_COUNT] = { 4, 1, 3, 1, 2, 3, 4, 3, 4 };

/* Each map's single control point until glMap sets one. */
static const float defaults[M_COUNT][4] = {
    { 1, 1, 1, 1 }, { 1 }, { 0, 0, 1 }, { 0 }, { 0, 0 }, { 0, 0, 0 }, { 0, 0, 0, 1 },
    { 0, 0, 0 }, { 0, 0, 0, 1 },
};

static int map1_index(GLenum target)
{
    return target >= GL_MAP1_COLOR_4 && target <= GL_MAP1_VERTEX_4 ? (int)(target - GL_MAP1_COLOR_4) : -1;
}

static int map2_index(GLenum target)
{
    return target >= GL_MAP2_COLOR_4 && target <= GL_MAP2_VERTEX_4 ? (int)(target - GL_MAP2_COLOR_4) : -1;
}

void gl_eval_init(gl_context *c)
{
    for (int i = 0; i < M_COUNT; i++) {
        size_t bytes = (size_t)comps[i] * sizeof(float);
        c->map1[i].u1 = 0.0f;
        c->map1[i].u2 = 1.0f;
        c->map1[i].order = 1;
        c->map1[i].pts = malloc(bytes);
        c->map2[i].u1 = c->map2[i].v1 = 0.0f;
        c->map2[i].u2 = c->map2[i].v2 = 1.0f;
        c->map2[i].uorder = c->map2[i].vorder = 1;
        c->map2[i].pts = malloc(bytes);
        if (c->map1[i].pts) memcpy(c->map1[i].pts, defaults[i], bytes);
        if (c->map2[i].pts) memcpy(c->map2[i].pts, defaults[i], bytes);
    }
    c->grid1_n = 1;
    c->grid1_u1 = 0.0f;
    c->grid1_u2 = 1.0f;
    c->grid2_un = c->grid2_vn = 1;
    c->grid2_u1 = c->grid2_v1 = 0.0f;
    c->grid2_u2 = c->grid2_v2 = 1.0f;
}

void gl_eval_free(gl_context *c)
{
    for (int i = 0; i < M_COUNT; i++) {
        free(c->map1[i].pts);
        free(c->map2[i].pts);
        c->map1[i].pts = c->map2[i].pts = NULL;
    }
}

GLboolean *gl_eval_cap(gl_context *c, GLenum cap)
{
    int i;
    if ((i = map1_index(cap)) >= 0) return &c->map1_on[i];
    if ((i = map2_index(cap)) >= 0) return &c->map2_on[i];
    if (cap == GL_AUTO_NORMAL) return &c->auto_normal;
    return NULL;
}

/* ---- evaluating -------------------------------------------------------- */

/* The Bernstein polynomials of degree order - 1 at t into b[0..order),
   and, if db, their derivatives: B'_i = n (B_{i-1} - B_i) of degree n-1. */
static void bernstein(int order, double t, double *b, double *db)
{
    int n = order - 1;
    b[0] = 1.0;
    if (db)
        db[0] = 0.0;
    for (int k = 1; k <= n; k++) {
        if (k == n && db) {         /* b holds degree n - 1 now */
            db[0] = -n * b[0];
            for (int i = 1; i < n; i++)
                db[i] = n * (b[i - 1] - b[i]);
            db[n] = n * b[n - 1];
        }
        b[k] = t * b[k - 1];
        for (int i = k - 1; i >= 1; i--)
            b[i] = (1.0 - t) * b[i] + t * b[i - 1];
        b[0] = (1.0 - t) * b[0];
    }
}

static void eval_map1(const struct gl_map1 *m, int k, float u, float *out)
{
    double b[LGL_MAX_EVAL_ORDER];
    bernstein(m->order, ((double)u - m->u1) / ((double)m->u2 - m->u1), b, NULL);
    for (int j = 0; j < k; j++) {
        double s = 0.0;
        for (int i = 0; i < m->order; i++)
            s += b[i] * m->pts[i * k + j];
        out[j] = (float)s;
    }
}

/* A patch at (u, v); with du, dv its partial derivatives too. */
static void eval_map2(const struct gl_map2 *m, int k, float u, float v, float *out,
                      float *du, float *dv)
{
    double bu[LGL_MAX_EVAL_ORDER], bv[LGL_MAX_EVAL_ORDER];
    double dbu[LGL_MAX_EVAL_ORDER], dbv[LGL_MAX_EVAL_ORDER];
    double su = (double)m->u2 - m->u1, sv = (double)m->v2 - m->v1;
    bernstein(m->uorder, ((double)u - m->u1) / su, bu, du ? dbu : NULL);
    bernstein(m->vorder, ((double)v - m->v1) / sv, bv, dv ? dbv : NULL);
    for (int c = 0; c < k; c++) {
        double s = 0.0, su_ = 0.0, sv_ = 0.0;
        for (int i = 0; i < m->uorder; i++)
            for (int j = 0; j < m->vorder; j++) {
                double r = m->pts[(i * m->vorder + j) * k + c];
                s += bu[i] * bv[j] * r;
                if (du) su_ += dbu[i] * bv[j] * r;
                if (dv) sv_ += bu[i] * dbv[j] * r;
            }
        out[c] = (float)s;
        if (du) du[c] = (float)(su_ / su);
        if (dv) dv[c] = (float)(sv_ / sv);
    }
}

/* The current values glEvalCoord replaces for one vertex. */
struct saved_current {
    float color[4], normal[3], tex[4], index;
};

static void save_current(gl_context *c, struct saved_current *s)
{
    memcpy(s->color, c->cur_color, sizeof s->color);
    memcpy(s->normal, c->cur_normal, sizeof s->normal);
    memcpy(s->tex, c->unit[0].cur_tex, sizeof s->tex);
    s->index = c->cur_index;
}

static void restore_current(gl_context *c, const struct saved_current *s, int color_changed)
{
    memcpy(c->cur_color, s->color, sizeof s->color);
    memcpy(c->cur_normal, s->normal, sizeof s->normal);
    memcpy(c->unit[0].cur_tex, s->tex, sizeof s->tex);
    c->cur_index = s->index;
    if (color_changed)
        gl_color_material_update(c);
}

/* The texture coordinate map in use: the one with the most components. */
static int tex_map(const GLboolean *on)
{
    for (int i = M_TEX4; i >= M_TEX1; i--)
        if (on[i])
            return i;
    return -1;
}

static void eval1(gl_context *c, float u)
{
    struct saved_current s;
    save_current(c, &s);
    float v[4];
    int vm = c->map1_on[M_VERTEX4] ? M_VERTEX4 : c->map1_on[M_VERTEX3] ? M_VERTEX3 : -1;
    if (c->map1_on[M_COLOR]) {
        eval_map1(&c->map1[M_COLOR], 4, u, c->cur_color);
        gl_color_material_update(c);
    }
    if (c->map1_on[M_INDEX]) {
        eval_map1(&c->map1[M_INDEX], 1, u, v);
        c->cur_index = v[0];
    }
    if (c->map1_on[M_NORMAL])
        eval_map1(&c->map1[M_NORMAL], 3, u, c->cur_normal);
    int tm = tex_map(c->map1_on);
    if (tm >= 0) {
        float t[4] = { 0, 0, 0, 1 };
        eval_map1(&c->map1[tm], comps[tm], u, t);
        memcpy(c->unit[0].cur_tex, t, sizeof t);
    }
    if (vm >= 0) {
        float p[4] = { 0, 0, 0, 1 };
        eval_map1(&c->map1[vm], comps[vm], u, p);
        gl_emit_vertex(c, p);
    }
    restore_current(c, &s, c->map1_on[M_COLOR]);
}

static void cross3(const float *a, const float *b, float *out)
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static void eval2(gl_context *c, float u, float v)
{
    struct saved_current s;
    save_current(c, &s);
    float t[4];
    int vm = c->map2_on[M_VERTEX4] ? M_VERTEX4 : c->map2_on[M_VERTEX3] ? M_VERTEX3 : -1;
    if (c->map2_on[M_COLOR]) {
        eval_map2(&c->map2[M_COLOR], 4, u, v, c->cur_color, NULL, NULL);
        gl_color_material_update(c);
    }
    if (c->map2_on[M_INDEX]) {
        eval_map2(&c->map2[M_INDEX], 1, u, v, t, NULL, NULL);
        c->cur_index = t[0];
    }
    int auto_n = c->auto_normal && vm >= 0;
    if (c->map2_on[M_NORMAL] && !auto_n)
        eval_map2(&c->map2[M_NORMAL], 3, u, v, c->cur_normal, NULL, NULL);
    int tm = tex_map(c->map2_on);
    if (tm >= 0) {
        float tc[4] = { 0, 0, 0, 1 };
        eval_map2(&c->map2[tm], comps[tm], u, v, tc, NULL, NULL);
        memcpy(c->unit[0].cur_tex, tc, sizeof tc);
    }
    if (vm >= 0) {
        float p[4] = { 0, 0, 0, 1 }, du[4] = { 0 }, dv[4] = { 0 };
        eval_map2(&c->map2[vm], comps[vm], u, v, p, auto_n ? du : NULL, auto_n ? dv : NULL);
        if (auto_n) {
            if (vm == M_VERTEX4) {
                /* The derivatives of (x, y, z) / w, times w^2 (only the
                   direction matters). */
                for (int i = 0; i < 3; i++) {
                    du[i] = du[i] * p[3] - p[i] * du[3];
                    dv[i] = dv[i] * p[3] - p[i] * dv[3];
                }
            }
            float n[3];
            cross3(du, dv, n);
            float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len > 0.0f)
                for (int i = 0; i < 3; i++)
                    n[i] /= len;
            memcpy(c->cur_normal, n, sizeof n);
        }
        gl_emit_vertex(c, p);
    }
    restore_current(c, &s, c->map2_on[M_COLOR]);
}

/* ---- glMap1, glMap2 ---------------------------------------------------- */

/* Control points from client memory (floats or doubles), packed. */
static float *pack_points(int n_u, int n_v, int ustride, int vstride, int k,
                          const GLfloat *pf, const GLdouble *pd)
{
    float *out = malloc((size_t)n_u * n_v * k * sizeof *out);
    if (!out)
        return NULL;
    for (int i = 0; i < n_u; i++)
        for (int j = 0; j < n_v; j++)
            for (int e = 0; e < k; e++) {
                size_t at = (size_t)i * ustride + (size_t)j * vstride + e;
                out[(i * n_v + j) * k + e] = pf ? pf[at] : (float)pd[at];
            }
    return out;
}

static void map1(GLenum target, float u1, float u2, GLint stride, GLint order,
                 const GLfloat *pf, const GLdouble *pd)
{
    GET_CONTEXT();
    int m = map1_index(target);
    int k = m >= 0 ? comps[m] : 0;
    int ok = m >= 0 && u1 != u2 && stride >= k && order >= 1 && order <= LGL_MAX_EVAL_ORDER;
    float *pts = NULL;
    if (ok && (pf || pd) && !(pts = pack_points(order, 1, stride, 0, k, pf, pd))) {
        gl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    if (c->list_mode) {
        /* Recorded packed: the stride becomes k. */
        const union gl_arg a[] = { AE(target), AF(u1), AF(u2), AI(ok ? k : stride), AI(order) };
        size_t bytes = pts ? (size_t)order * k * sizeof *pts : 0;
        if (gl_list_save_blob(c, OP_MAP1, 5, a, pts, bytes)) {
            free(pts);
            return;
        }
    }
    if (c->in_begin) { free(pts); gl_error(c, GL_INVALID_OPERATION); return; }
    if (m < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    if (!ok) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!pts)
        return;
    struct gl_map1 *mp = &c->map1[m];
    free(mp->pts);
    mp->pts = pts;
    mp->u1 = u1;
    mp->u2 = u2;
    mp->order = order;
}

void GLAPIENTRY glMap1f(GLenum target, GLfloat u1, GLfloat u2, GLint stride, GLint order,
                        const GLfloat *points)
{
    map1(target, u1, u2, stride, order, points, NULL);
}

void GLAPIENTRY glMap1d(GLenum target, GLdouble u1, GLdouble u2, GLint stride, GLint order,
                        const GLdouble *points)
{
    map1(target, (float)u1, (float)u2, stride, order, NULL, points);
}

static void map2(GLenum target, float u1, float u2, GLint ustride, GLint uorder,
                 float v1, float v2, GLint vstride, GLint vorder,
                 const GLfloat *pf, const GLdouble *pd)
{
    GET_CONTEXT();
    int m = map2_index(target);
    int k = m >= 0 ? comps[m] : 0;
    int ok = m >= 0 && u1 != u2 && v1 != v2 && ustride >= k && vstride >= k &&
             uorder >= 1 && uorder <= LGL_MAX_EVAL_ORDER &&
             vorder >= 1 && vorder <= LGL_MAX_EVAL_ORDER;
    float *pts = NULL;
    if (ok && (pf || pd) && !(pts = pack_points(uorder, vorder, ustride, vstride, k, pf, pd))) {
        gl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    if (c->list_mode) {
        const union gl_arg a[] = { AE(target), AF(u1), AF(u2), AI(ok ? vorder * k : ustride),
                                   AI(uorder), AF(v1), AF(v2), AI(ok ? k : vstride), AI(vorder) };
        size_t bytes = pts ? (size_t)uorder * vorder * k * sizeof *pts : 0;
        if (gl_list_save_blob(c, OP_MAP2, 9, a, pts, bytes)) {
            free(pts);
            return;
        }
    }
    if (c->in_begin) { free(pts); gl_error(c, GL_INVALID_OPERATION); return; }
    if (m < 0) { gl_error(c, GL_INVALID_ENUM); return; }
    if (!ok) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!pts)
        return;
    struct gl_map2 *mp = &c->map2[m];
    free(mp->pts);
    mp->pts = pts;
    mp->u1 = u1;
    mp->u2 = u2;
    mp->v1 = v1;
    mp->v2 = v2;
    mp->uorder = uorder;
    mp->vorder = vorder;
}

void GLAPIENTRY glMap2f(GLenum target, GLfloat u1, GLfloat u2, GLint ustride, GLint uorder,
                        GLfloat v1, GLfloat v2, GLint vstride, GLint vorder, const GLfloat *points)
{
    map2(target, u1, u2, ustride, uorder, v1, v2, vstride, vorder, points, NULL);
}

void GLAPIENTRY glMap2d(GLenum target, GLdouble u1, GLdouble u2, GLint ustride, GLint uorder,
                        GLdouble v1, GLdouble v2, GLint vstride, GLint vorder, const GLdouble *points)
{
    map2(target, (float)u1, (float)u2, ustride, uorder, (float)v1, (float)v2, vstride, vorder,
         NULL, points);
}

/* ---- glEvalCoord ------------------------------------------------------- */

void GLAPIENTRY glEvalCoord1f(GLfloat u)
{
    GET_CONTEXT();
    LIST_SAVE(OP_EVAL_COORD1, AF(u));
    eval1(c, u);
}

void GLAPIENTRY glEvalCoord1d(GLdouble u) { glEvalCoord1f((GLfloat)u); }
void GLAPIENTRY glEvalCoord1fv(const GLfloat *u) { glEvalCoord1f(u[0]); }
void GLAPIENTRY glEvalCoord1dv(const GLdouble *u) { glEvalCoord1f((GLfloat)u[0]); }

void GLAPIENTRY glEvalCoord2f(GLfloat u, GLfloat v)
{
    GET_CONTEXT();
    LIST_SAVE(OP_EVAL_COORD2, AF(u), AF(v));
    eval2(c, u, v);
}

void GLAPIENTRY glEvalCoord2d(GLdouble u, GLdouble v) { glEvalCoord2f((GLfloat)u, (GLfloat)v); }
void GLAPIENTRY glEvalCoord2fv(const GLfloat *u) { glEvalCoord2f(u[0], u[1]); }
void GLAPIENTRY glEvalCoord2dv(const GLdouble *u) { glEvalCoord2f((GLfloat)u[0], (GLfloat)u[1]); }

/* ---- grids ------------------------------------------------------------- */

void GLAPIENTRY glMapGrid1f(GLint un, GLfloat u1, GLfloat u2)
{
    GET_CONTEXT();
    LIST_SAVE(OP_MAP_GRID1, AI(un), AF(u1), AF(u2));
    OUTSIDE_BEGIN();
    if (un <= 0) { gl_error(c, GL_INVALID_VALUE); return; }
    c->grid1_n = un;
    c->grid1_u1 = u1;
    c->grid1_u2 = u2;
}

void GLAPIENTRY glMapGrid1d(GLint un, GLdouble u1, GLdouble u2)
{
    glMapGrid1f(un, (GLfloat)u1, (GLfloat)u2);
}

void GLAPIENTRY glMapGrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2)
{
    GET_CONTEXT();
    LIST_SAVE(OP_MAP_GRID2, AI(un), AF(u1), AF(u2), AI(vn), AF(v1), AF(v2));
    OUTSIDE_BEGIN();
    if (un <= 0 || vn <= 0) { gl_error(c, GL_INVALID_VALUE); return; }
    c->grid2_un = un;
    c->grid2_u1 = u1;
    c->grid2_u2 = u2;
    c->grid2_vn = vn;
    c->grid2_v1 = v1;
    c->grid2_v2 = v2;
}

void GLAPIENTRY glMapGrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2)
{
    glMapGrid2f(un, (GLfloat)u1, (GLfloat)u2, vn, (GLfloat)v1, (GLfloat)v2);
}

/* Grid point i of n from a to b: the last one is exactly b. */
static float grid(int i, int n, float a, float b)
{
    return i == n ? b : a + (float)i * (b - a) / (float)n;
}

#define GU1(i) grid(i, c->grid1_n, c->grid1_u1, c->grid1_u2)
#define GU2(i) grid(i, c->grid2_un, c->grid2_u1, c->grid2_u2)
#define GV2(j) grid(j, c->grid2_vn, c->grid2_v1, c->grid2_v2)

void GLAPIENTRY glEvalPoint1(GLint i)
{
    GET_CONTEXT();
    LIST_SAVE(OP_EVAL_POINT1, AI(i));
    eval1(c, GU1(i));
}

void GLAPIENTRY glEvalPoint2(GLint i, GLint j)
{
    GET_CONTEXT();
    LIST_SAVE(OP_EVAL_POINT2, AI(i), AI(j));
    eval2(c, GU2(i), GV2(j));
}

/* glEvalMesh is glBegin, glEvalCoord over the grid, glEnd (spec 5.1).
   It runs with recording off: under GL_COMPILE_AND_EXECUTE the mesh is
   in the list once, as itself. */
void GLAPIENTRY glEvalMesh1(GLenum mode, GLint i1, GLint i2)
{
    GET_CONTEXT();
    LIST_SAVE(OP_EVAL_MESH1, AE(mode), AI(i1), AI(i2));
    OUTSIDE_BEGIN();
    if (mode != GL_POINT && mode != GL_LINE) { gl_error(c, GL_INVALID_ENUM); return; }
    GLenum list_mode = c->list_mode;
    c->list_mode = 0;
    glBegin(mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP);
    for (int i = i1; i <= i2; i++)
        eval1(c, GU1(i));
    glEnd();
    c->list_mode = list_mode;
}

void GLAPIENTRY glEvalMesh2(GLenum mode, GLint i1, GLint i2, GLint j1, GLint j2)
{
    GET_CONTEXT();
    LIST_SAVE(OP_EVAL_MESH2, AE(mode), AI(i1), AI(i2), AI(j1), AI(j2));
    OUTSIDE_BEGIN();
    if (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    GLenum list_mode = c->list_mode;
    c->list_mode = 0;
    switch (mode) {
    case GL_FILL:
        for (int i = i1; i < i2; i++) {
            glBegin(GL_QUAD_STRIP);
            for (int j = j1; j <= j2; j++) {
                eval2(c, GU2(i), GV2(j));
                eval2(c, GU2(i + 1), GV2(j));
            }
            glEnd();
        }
        break;
    case GL_LINE:
        for (int i = i1; i <= i2; i++) {
            glBegin(GL_LINE_STRIP);
            for (int j = j1; j <= j2; j++)
                eval2(c, GU2(i), GV2(j));
            glEnd();
        }
        for (int j = j1; j <= j2; j++) {
            glBegin(GL_LINE_STRIP);
            for (int i = i1; i <= i2; i++)
                eval2(c, GU2(i), GV2(j));
            glEnd();
        }
        break;
    default:
        glBegin(GL_POINTS);
        for (int i = i1; i <= i2; i++)
            for (int j = j1; j <= j2; j++)
                eval2(c, GU2(i), GV2(j));
        glEnd();
        break;
    }
    c->list_mode = list_mode;
}

/* ---- glGetMap ---------------------------------------------------------- */

/* The values a query gives: *src points at them (small for ORDER and
   DOMAIN); the count, 0 after an error. */
static int map_values(gl_context *c, GLenum target, GLenum query, const float **src, float small[4])
{
    int m1 = map1_index(target), m2 = map2_index(target);
    if (m1 < 0 && m2 < 0) { gl_error(c, GL_INVALID_ENUM); return 0; }
    switch (query) {
    case GL_COEFF:
        if (m1 >= 0) {
            *src = c->map1[m1].pts;
            return c->map1[m1].order * comps[m1];
        }
        *src = c->map2[m2].pts;
        return c->map2[m2].uorder * c->map2[m2].vorder * comps[m2];
    case GL_ORDER:
        *src = small;
        if (m1 >= 0) {
            small[0] = (float)c->map1[m1].order;
            return 1;
        }
        small[0] = (float)c->map2[m2].uorder;
        small[1] = (float)c->map2[m2].vorder;
        return 2;
    case GL_DOMAIN:
        *src = small;
        if (m1 >= 0) {
            small[0] = c->map1[m1].u1;
            small[1] = c->map1[m1].u2;
            return 2;
        }
        small[0] = c->map2[m2].u1;
        small[1] = c->map2[m2].u2;
        small[2] = c->map2[m2].v1;
        small[3] = c->map2[m2].v2;
        return 4;
    }
    gl_error(c, GL_INVALID_ENUM);
    return 0;
}

#define GET_MAP(conv) \
    GET_CONTEXT(); \
    OUTSIDE_BEGIN(); \
    const float *src = NULL; \
    float small[4]; \
    int n = map_values(c, target, query, &src, small); \
    for (int i = 0; i < n && src; i++) \
        v[i] = conv(src[i]);

#define TO_F(x) (x)
#define TO_D(x) ((GLdouble)(x))
#define TO_I(x) ((GLint)lrintf(x))

void GLAPIENTRY glGetMapfv(GLenum target, GLenum query, GLfloat *v) { GET_MAP(TO_F) }
void GLAPIENTRY glGetMapdv(GLenum target, GLenum query, GLdouble *v) { GET_MAP(TO_D) }
void GLAPIENTRY glGetMapiv(GLenum target, GLenum query, GLint *v) { GET_MAP(TO_I) }
