/*
 * Lighting: the colour of a vertex from lights and a material, instead of
 * glColor (GL 1.1 spec, section 2.13). With GL_LIGHTING on, each vertex
 * gets
 *
 *   colour = emission + ambient_m * ambient_model
 *          + sum over the enabled lights i of  att_i * spot_i * (
 *                ambient_m * ambient_i
 *              + max(n . L, 0) * diffuse_m * diffuse_i
 *              + max(n . H, 0)^shininess * specular_m * specular_i )
 *
 *   n      the normal in eye coordinates (glNormal through the inverse
 *          transpose of the modelview matrix)
 *   L      the unit direction from the vertex to the light
 *   H      the "half vector", halfway between L and the direction to the
 *          eye: the highlight is brightest where n points along it
 *   att    1 / (constant + linear d + quadratic d^2), d the distance to
 *          the light; 1 for a light at infinity (position w = 0)
 *   spot   for a spotlight: 0 outside its cone, else (cosine of the angle
 *          from its axis)^exponent
 *
 * The specular term needs n . L > 0 too: a surface facing away from the
 * light has no highlight. Alpha is the diffuse material's alpha. With
 * two-sided lighting (GL_LIGHT_MODEL_TWO_SIDE) back faces are lit again
 * with the back material and the normal reversed; clip.c picks the back
 * colour for a back-facing polygon.
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

static void set4(float *d, float a, float b, float c_, float e)
{
    d[0] = a; d[1] = b; d[2] = c_; d[3] = e;
}

void gl_light_init(gl_context *c)
{
    for (int i = 0; i < LGL_MAX_LIGHTS; i++) {
        struct gl_light *l = &c->light[i];
        memset(l, 0, sizeof *l);
        set4(l->ambient, 0, 0, 0, 1);
        if (i == 0) {           /* light 0 is white; the others black */
            set4(l->diffuse, 1, 1, 1, 1);
            set4(l->specular, 1, 1, 1, 1);
        } else {
            set4(l->diffuse, 0, 0, 0, 1);
            set4(l->specular, 0, 0, 0, 1);
        }
        set4(l->position, 0, 0, 1, 0);
        l->spot_dir[2] = -1;
        l->spot_cutoff = 180;
        l->att[0] = 1;
    }
    for (int f = 0; f < 2; f++) {
        struct gl_material *m = &c->material[f];
        set4(m->ambient, 0.2f, 0.2f, 0.2f, 1);
        set4(m->diffuse, 0.8f, 0.8f, 0.8f, 1);
        set4(m->specular, 0, 0, 0, 1);
        set4(m->emission, 0, 0, 0, 1);
        m->shininess = 0;
    }
    set4(c->light_model_ambient, 0.2f, 0.2f, 0.2f, 1);
    c->color_material_face = GL_FRONT_AND_BACK;
    c->color_material_mode = GL_AMBIENT_AND_DIFFUSE;
}

/* The normal transforms by the inverse transpose of the modelview matrix
   (n * M^-1, as a row vector), so it stays perpendicular to the surface
   under non-uniform scaling. */
void gl_eye_normal(gl_context *c, float out[3])
{
    const float *mi = gl_modelview_inverse(c);
    const float *n = c->cur_normal;
    for (int j = 0; j < 3; j++)
        out[j] = n[0] * mi[j * 4 + 0] + n[1] * mi[j * 4 + 1] + n[2] * mi[j * 4 + 2];
    if (c->normalize) {
        float len = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        if (len > 0.0f) {
            out[0] /= len; out[1] /= len; out[2] /= len;
        }
    }
}

static float dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float normalize3(float *v)
{
    float len = sqrtf(dot3(v, v));
    if (len > 0.0f) {
        v[0] /= len; v[1] /= len; v[2] /= len;
    }
    return len;
}

/* One side: material m, normal n, the vertex at eye position eye. */
static void shade(gl_context *c, const struct gl_material *m, const float *eye,
                  const float *n, float *out)
{
    float col[3];
    for (int k = 0; k < 3; k++)
        col[k] = m->emission[k] + m->ambient[k] * c->light_model_ambient[k];

    /* The vertex as a point (eye w is 1 unless the program used w). */
    float vw = eye[3] != 0.0f ? eye[3] : 1.0f;
    float vp[3] = { eye[0] / vw, eye[1] / vw, eye[2] / vw };
    float to_eye[3] = { 0, 0, 1 };      /* the viewer at infinity, along +z */
    if (c->local_viewer) {
        to_eye[0] = -vp[0]; to_eye[1] = -vp[1]; to_eye[2] = -vp[2];
        normalize3(to_eye);
    }

    for (int i = 0; i < LGL_MAX_LIGHTS; i++) {
        const struct gl_light *l = &c->light[i];
        if (!l->on)
            continue;
        float L[3], att = 1.0f;
        if (l->position[3] == 0.0f) {
            memcpy(L, l->position, sizeof L);
            normalize3(L);
        } else {
            float pw = l->position[3];
            for (int k = 0; k < 3; k++)
                L[k] = l->position[k] / pw - vp[k];
            float d = normalize3(L);
            float den = l->att[0] + l->att[1] * d + l->att[2] * d * d;
            att = den > 0.0f ? 1.0f / den : 1.0f;
        }
        if (l->spot_cutoff != 180.0f) {
            float sd[3];
            memcpy(sd, l->spot_dir, sizeof sd);
            normalize3(sd);
            /* The angle between the spot axis and light -> vertex. */
            float cosa = -dot3(L, sd);
            if (cosa < cosf(l->spot_cutoff * (float)(M_PI / 180.0)))
                continue;           /* outside the cone: no light at all */
            att *= l->spot_exp != 0.0f ? powf(cosa > 0 ? cosa : 0, l->spot_exp) : 1.0f;
        }
        if (att == 0.0f)
            continue;
        float term[3];
        for (int k = 0; k < 3; k++)
            term[k] = m->ambient[k] * l->ambient[k];
        float ndl = dot3(n, L);
        if (ndl > 0.0f) {
            for (int k = 0; k < 3; k++)
                term[k] += ndl * m->diffuse[k] * l->diffuse[k];
            float H[3] = { L[0] + to_eye[0], L[1] + to_eye[1], L[2] + to_eye[2] };
            normalize3(H);
            float ndh = dot3(n, H);
            if (ndh > 0.0f) {
                float s = m->shininess != 0.0f ? powf(ndh, m->shininess) : 1.0f;
                for (int k = 0; k < 3; k++)
                    term[k] += s * m->specular[k] * l->specular[k];
            }
        }
        for (int k = 0; k < 3; k++)
            col[k] += att * term[k];
    }
    /* Colours are clamped after lighting, before they are interpolated. */
    for (int k = 0; k < 3; k++)
        out[k] = gl_clampf(col[k]);
    out[3] = gl_clampf(m->diffuse[3]);
}

void gl_light_vertex(gl_context *c, struct gl_vertex *v)
{
    float n[3];
    gl_eye_normal(c, n);
    shade(c, &c->material[0], v->eye, n, &v->attr[A_R]);
    if (c->two_side) {
        float nb[3] = { -n[0], -n[1], -n[2] };
        shade(c, &c->material[1], v->eye, nb, v->back);
    } else {
        memcpy(v->back, &v->attr[A_R], 4 * sizeof(float));
    }
}

/* ---- materials --------------------------------------------------------- */

/* The material colour(s) a pname names, for one face. */
static void material_set(struct gl_material *m, GLenum pname, const float *p)
{
    switch (pname) {
    case GL_AMBIENT:  memcpy(m->ambient, p, 4 * sizeof(float)); break;
    case GL_DIFFUSE:  memcpy(m->diffuse, p, 4 * sizeof(float)); break;
    case GL_SPECULAR: memcpy(m->specular, p, 4 * sizeof(float)); break;
    case GL_EMISSION: memcpy(m->emission, p, 4 * sizeof(float)); break;
    case GL_AMBIENT_AND_DIFFUSE:
        memcpy(m->ambient, p, 4 * sizeof(float));
        memcpy(m->diffuse, p, 4 * sizeof(float));
        break;
    case GL_SHININESS: m->shininess = p[0]; break;
    }
}

void gl_color_material_update(gl_context *c)
{
    if (!c->color_material)
        return;
    GLenum f = c->color_material_face;
    if (f == GL_FRONT || f == GL_FRONT_AND_BACK)
        material_set(&c->material[0], c->color_material_mode, c->cur_color);
    if (f == GL_BACK || f == GL_FRONT_AND_BACK)
        material_set(&c->material[1], c->color_material_mode, c->cur_color);
}

static int is_face(GLenum f)
{
    return f == GL_FRONT || f == GL_BACK || f == GL_FRONT_AND_BACK;
}

/* glMaterial is allowed between glBegin and glEnd. */
static void material(GLenum face, GLenum pname, const float *p)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_MATERIAL, AE(face), AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    if (!is_face(face)) { gl_error(c, GL_INVALID_ENUM); return; }
    switch (pname) {
    case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION:
    case GL_AMBIENT_AND_DIFFUSE:
        break;
    case GL_SHININESS:
        if (p[0] < 0.0f || p[0] > 128.0f) { gl_error(c, GL_INVALID_VALUE); return; }
        break;
    case GL_COLOR_INDEXES:
        return;                 /* colour-index mode only */
    default:
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (face != GL_BACK) material_set(&c->material[0], pname, p);
    if (face != GL_FRONT) material_set(&c->material[1], pname, p);
    gl_color_material_update(c);        /* what follows the colour still does */
}

/* Integer colours map the whole range to -1..1. */
static float int_color(GLint v)
{
    return (float)((2.0 * v + 1.0) / 4294967295.0);
}

void GLAPIENTRY glMaterialf(GLenum face, GLenum pname, GLfloat param)
{
    if (pname != GL_SHININESS) { GET_VERTEX_CONTEXT(); gl_error(c, GL_INVALID_ENUM); return; }
    float p[4] = { param, 0, 0, 0 };
    material(face, pname, p);
}

void GLAPIENTRY glMateriali(GLenum face, GLenum pname, GLint param) { glMaterialf(face, pname, (GLfloat)param); }

void GLAPIENTRY glMaterialfv(GLenum face, GLenum pname, const GLfloat *params)
{
    float p[4] = { params[0], 0, 0, 0 };
    if (pname != GL_SHININESS && pname != GL_COLOR_INDEXES)
        memcpy(p, params, sizeof p);
    material(face, pname, p);
}

void GLAPIENTRY glMaterialiv(GLenum face, GLenum pname, const GLint *params)
{
    float p[4] = { (float)params[0], 0, 0, 0 };
    if (pname != GL_SHININESS && pname != GL_COLOR_INDEXES)
        for (int i = 0; i < 4; i++) p[i] = int_color(params[i]);
    material(face, pname, p);
}

static int get_material(gl_context *c, GLenum face, GLenum pname, float *out)
{
    if (face != GL_FRONT && face != GL_BACK) { gl_error(c, GL_INVALID_ENUM); return 0; }
    const struct gl_material *m = &c->material[face == GL_BACK];
    switch (pname) {
    case GL_AMBIENT:  memcpy(out, m->ambient, 4 * sizeof(float)); return 4;
    case GL_DIFFUSE:  memcpy(out, m->diffuse, 4 * sizeof(float)); return 4;
    case GL_SPECULAR: memcpy(out, m->specular, 4 * sizeof(float)); return 4;
    case GL_EMISSION: memcpy(out, m->emission, 4 * sizeof(float)); return 4;
    case GL_SHININESS: out[0] = m->shininess; return 1;
    case GL_COLOR_INDEXES: out[0] = 0; out[1] = 1; out[2] = 1; return 3;
    }
    gl_error(c, GL_INVALID_ENUM);
    return 0;
}

static GLint color_to_int(float v)
{
    double r = ((4294967295.0 * v) - 1.0) / 2.0;
    if (r > 2147483647.0) r = 2147483647.0;
    if (r < -2147483648.0) r = -2147483648.0;
    return (GLint)r;
}

void GLAPIENTRY glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_material(c, face, pname, v);
    for (int i = 0; i < n; i++) params[i] = v[i];
}

void GLAPIENTRY glGetMaterialiv(GLenum face, GLenum pname, GLint *params)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_material(c, face, pname, v);
    for (int i = 0; i < n; i++)
        params[i] = n == 4 ? color_to_int(v[i]) : (GLint)lrintf(v[i]);
}

void GLAPIENTRY glColorMaterial(GLenum face, GLenum mode)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_COLOR_MATERIAL, AE(face), AE(mode));
    OUTSIDE_BEGIN();
    if (!is_face(face) || (mode != GL_EMISSION && mode != GL_AMBIENT && mode != GL_DIFFUSE &&
                           mode != GL_SPECULAR && mode != GL_AMBIENT_AND_DIFFUSE)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->color_material_face = face;
    c->color_material_mode = mode;
    gl_color_material_update(c);
}

/* ---- lights ------------------------------------------------------------ */

static void light(GLenum which, GLenum pname, const float *p)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_LIGHT, AE(which), AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    OUTSIDE_BEGIN();
    if (which < GL_LIGHT0 || which >= GL_LIGHT0 + LGL_MAX_LIGHTS) { gl_error(c, GL_INVALID_ENUM); return; }
    struct gl_light *l = &c->light[which - GL_LIGHT0];
    const float *mv = c->modelview.m[c->modelview.depth];
    switch (pname) {
    case GL_AMBIENT:  memcpy(l->ambient, p, 4 * sizeof(float)); break;
    case GL_DIFFUSE:  memcpy(l->diffuse, p, 4 * sizeof(float)); break;
    case GL_SPECULAR: memcpy(l->specular, p, 4 * sizeof(float)); break;
    case GL_POSITION:
        gl_mat_transform(l->position, mv, p);
        break;
    case GL_SPOT_DIRECTION:     /* a direction: the upper 3 x 3 only */
        for (int j = 0; j < 3; j++)
            l->spot_dir[j] = mv[j] * p[0] + mv[4 + j] * p[1] + mv[8 + j] * p[2];
        break;
    case GL_SPOT_EXPONENT:
        if (p[0] < 0.0f || p[0] > 128.0f) { gl_error(c, GL_INVALID_VALUE); return; }
        l->spot_exp = p[0];
        break;
    case GL_SPOT_CUTOFF:
        if ((p[0] < 0.0f || p[0] > 90.0f) && p[0] != 180.0f) { gl_error(c, GL_INVALID_VALUE); return; }
        l->spot_cutoff = p[0];
        break;
    case GL_CONSTANT_ATTENUATION:
    case GL_LINEAR_ATTENUATION:
    case GL_QUADRATIC_ATTENUATION:
        if (p[0] < 0.0f) { gl_error(c, GL_INVALID_VALUE); return; }
        l->att[pname - GL_CONSTANT_ATTENUATION] = p[0];
        break;
    default:
        gl_error(c, GL_INVALID_ENUM);
    }
}

static int light_vector(GLenum pname)
{
    return pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR ||
           pname == GL_POSITION || pname == GL_SPOT_DIRECTION;
}

void GLAPIENTRY glLightf(GLenum which, GLenum pname, GLfloat param)
{
    if (light_vector(pname)) { GET_VERTEX_CONTEXT(); gl_error(c, GL_INVALID_ENUM); return; }
    float p[4] = { param, 0, 0, 0 };
    light(which, pname, p);
}

void GLAPIENTRY glLighti(GLenum which, GLenum pname, GLint param) { glLightf(which, pname, (GLfloat)param); }

void GLAPIENTRY glLightfv(GLenum which, GLenum pname, const GLfloat *params)
{
    float p[4] = { params[0], 0, 0, 0 };
    if (pname == GL_SPOT_DIRECTION)
        memcpy(p, params, 3 * sizeof(float));
    else if (light_vector(pname))
        memcpy(p, params, sizeof p);
    light(which, pname, p);
}

void GLAPIENTRY glLightiv(GLenum which, GLenum pname, const GLint *params)
{
    float p[4] = { (float)params[0], 0, 0, 0 };
    if (pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR)
        for (int i = 0; i < 4; i++) p[i] = int_color(params[i]);
    else if (pname == GL_POSITION)
        for (int i = 0; i < 4; i++) p[i] = (float)params[i];
    else if (pname == GL_SPOT_DIRECTION)
        for (int i = 0; i < 3; i++) p[i] = (float)params[i];
    light(which, pname, p);
}

static int get_light(gl_context *c, GLenum which, GLenum pname, float *out)
{
    if (which < GL_LIGHT0 || which >= GL_LIGHT0 + LGL_MAX_LIGHTS) { gl_error(c, GL_INVALID_ENUM); return 0; }
    const struct gl_light *l = &c->light[which - GL_LIGHT0];
    switch (pname) {
    case GL_AMBIENT:  memcpy(out, l->ambient, 4 * sizeof(float)); return 4;
    case GL_DIFFUSE:  memcpy(out, l->diffuse, 4 * sizeof(float)); return 4;
    case GL_SPECULAR: memcpy(out, l->specular, 4 * sizeof(float)); return 4;
    case GL_POSITION: memcpy(out, l->position, 4 * sizeof(float)); return -4;  /* not a colour */
    case GL_SPOT_DIRECTION: memcpy(out, l->spot_dir, 3 * sizeof(float)); return -3;
    case GL_SPOT_EXPONENT: out[0] = l->spot_exp; return -1;
    case GL_SPOT_CUTOFF: out[0] = l->spot_cutoff; return -1;
    case GL_CONSTANT_ATTENUATION: out[0] = l->att[0]; return -1;
    case GL_LINEAR_ATTENUATION: out[0] = l->att[1]; return -1;
    case GL_QUADRATIC_ATTENUATION: out[0] = l->att[2]; return -1;
    }
    gl_error(c, GL_INVALID_ENUM);
    return 0;
}

void GLAPIENTRY glGetLightfv(GLenum which, GLenum pname, GLfloat *params)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_light(c, which, pname, v);
    for (int i = 0; i < (n < 0 ? -n : n); i++) params[i] = v[i];
}

void GLAPIENTRY glGetLightiv(GLenum which, GLenum pname, GLint *params)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    float v[4];
    int n = get_light(c, which, pname, v);
    if (n > 0)
        for (int i = 0; i < n; i++) params[i] = color_to_int(v[i]);
    else
        for (int i = 0; i < -n; i++) params[i] = (GLint)lrintf(v[i]);
}

static void light_model(GLenum pname, const float *p)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_LIGHT_MODEL, AE(pname), AF(p[0]), AF(p[1]), AF(p[2]), AF(p[3]));
    OUTSIDE_BEGIN();
    switch (pname) {
    case GL_LIGHT_MODEL_AMBIENT: memcpy(c->light_model_ambient, p, 4 * sizeof(float)); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: c->local_viewer = p[0] != 0.0f; break;
    case GL_LIGHT_MODEL_TWO_SIDE: c->two_side = p[0] != 0.0f; break;
    default: gl_error(c, GL_INVALID_ENUM);
    }
}

void GLAPIENTRY glLightModelf(GLenum pname, GLfloat param)
{
    if (pname == GL_LIGHT_MODEL_AMBIENT) { GET_VERTEX_CONTEXT(); gl_error(c, GL_INVALID_ENUM); return; }
    float p[4] = { param, 0, 0, 0 };
    light_model(pname, p);
}

void GLAPIENTRY glLightModeli(GLenum pname, GLint param) { glLightModelf(pname, (GLfloat)param); }

void GLAPIENTRY glLightModelfv(GLenum pname, const GLfloat *params)
{
    float p[4] = { params[0], 0, 0, 0 };
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        memcpy(p, params, sizeof p);
    light_model(pname, p);
}

void GLAPIENTRY glLightModeliv(GLenum pname, const GLint *params)
{
    float p[4] = { (float)params[0], 0, 0, 0 };
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        for (int i = 0; i < 4; i++) p[i] = int_color(params[i]);
    light_model(pname, p);
}

/* ---- user clip planes -------------------------------------------------- */

void GLAPIENTRY glClipPlane(GLenum plane, const GLdouble *eq)
{
    GET_VERTEX_CONTEXT();
    LIST_SAVE(OP_CLIP_PLANE, AE(plane), AD(eq[0]), AD(eq[1]), AD(eq[2]), AD(eq[3]));
    OUTSIDE_BEGIN();
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + LGL_MAX_CLIP_PLANES) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    /* Kept in eye coordinates: the plane times the inverse modelview. */
    const float *mi = gl_modelview_inverse(c);
    float *p = c->user_plane[plane - GL_CLIP_PLANE0];
    for (int j = 0; j < 4; j++)
        p[j] = (float)(eq[0] * mi[j * 4 + 0] + eq[1] * mi[j * 4 + 1] +
                       eq[2] * mi[j * 4 + 2] + eq[3] * mi[j * 4 + 3]);
}

void GLAPIENTRY glGetClipPlane(GLenum plane, GLdouble *eq)
{
    GET_VERTEX_CONTEXT();
    OUTSIDE_BEGIN();
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + LGL_MAX_CLIP_PLANES) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    for (int j = 0; j < 4; j++)
        eq[j] = c->user_plane[plane - GL_CLIP_PLANE0][j];
}
