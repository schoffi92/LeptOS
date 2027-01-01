/*
 * GLU's matrix helpers and strings: gluPerspective, gluLookAt,
 * gluOrtho2D, gluPickMatrix, gluProject, gluUnProject, gluUnProject4,
 * gluErrorString, gluGetString, gluCheckExtension.
 *
 * Each one is a few lines of arithmetic on top of GL: a matrix built here
 * and multiplied onto the current one with glMultMatrixd, or the
 * transform GL does to a vertex (modelview, projection, divide by w,
 * viewport) done or undone in doubles. Matrices are column-major, as GL
 * gives them.
 */
#include <GL/glu.h>
#include <math.h>
#include <string.h>

/* ---- building matrices ------------------------------------------------- */

void GLAPIENTRY gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar)
{
    double rad = fovy * M_PI / 360.0;       /* half the angle */
    double dz = zFar - zNear, s = sin(rad);
    if (dz == 0.0 || s == 0.0 || aspect == 0.0)
        return;
    double f = cos(rad) / s;                /* cot(fovy / 2) */
    GLdouble m[16] = {
        f / aspect, 0, 0, 0,
        0, f, 0, 0,
        0, 0, -(zFar + zNear) / dz, -1,
        0, 0, -2.0 * zNear * zFar / dz, 0 };
    glMultMatrixd(m);
}

static void normalize(double v[3])
{
    double l = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l != 0.0)
        for (int i = 0; i < 3; i++)
            v[i] /= l;
}

static void cross(const double a[3], const double b[3], double out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

/* The eye at `eye` looking at `center`, `up` pointing up: a rotation that
   turns the view direction into -z and up into +y, after moving the eye
   to the origin. */
void GLAPIENTRY gluLookAt(GLdouble eyeX, GLdouble eyeY, GLdouble eyeZ,
                          GLdouble centerX, GLdouble centerY, GLdouble centerZ,
                          GLdouble upX, GLdouble upY, GLdouble upZ)
{
    double f[3] = { centerX - eyeX, centerY - eyeY, centerZ - eyeZ };
    double up[3] = { upX, upY, upZ }, s[3], u[3];
    normalize(f);
    cross(f, up, s);
    normalize(s);
    cross(s, f, u);
    GLdouble m[16] = {
        s[0], u[0], -f[0], 0,
        s[1], u[1], -f[1], 0,
        s[2], u[2], -f[2], 0,
        0, 0, 0, 1 };
    glMultMatrixd(m);
    glTranslated(-eyeX, -eyeY, -eyeZ);
}

void GLAPIENTRY gluOrtho2D(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top)
{
    glOrtho(left, right, bottom, top, -1.0, 1.0);
}

/* A projection limited to a delX x delY box around window point (x, y):
   what is there fills the whole view volume (for selection). */
void GLAPIENTRY gluPickMatrix(GLdouble x, GLdouble y, GLdouble delX, GLdouble delY, GLint *viewport)
{
    if (delX <= 0.0 || delY <= 0.0)
        return;
    glTranslated((viewport[2] - 2.0 * (x - viewport[0])) / delX,
                 (viewport[3] - 2.0 * (y - viewport[1])) / delY, 0.0);
    glScaled(viewport[2] / delX, viewport[3] / delY, 1.0);
}

/* ---- projecting -------------------------------------------------------- */

static void transform(const double *m, const double in[4], double out[4])
{
    for (int r = 0; r < 4; r++)
        out[r] = m[r] * in[0] + m[4 + r] * in[1] + m[8 + r] * in[2] + m[12 + r] * in[3];
}

static void mul(const double *a, const double *b, double *out)    /* out = a b */
{
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            out[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] +
                             a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
}

/* Gauss-Jordan with partial pivoting; 0 if m is singular. */
static int invert(const double *m, double *out)
{
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            a[r][c] = m[c * 4 + r];
            a[r][c + 4] = r == c;
        }
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c]))
                p = r;
        if (a[p][c] == 0.0)
            return 0;
        if (p != c)
            for (int k = 0; k < 8; k++) {
                double t = a[c][k];
                a[c][k] = a[p][k];
                a[p][k] = t;
            }
        double d = a[c][c];
        for (int k = 0; k < 8; k++)
            a[c][k] /= d;
        for (int r = 0; r < 4; r++)
            if (r != c && a[r][c] != 0.0) {
                double f = a[r][c];
                for (int k = 0; k < 8; k++)
                    a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            out[c * 4 + r] = a[r][c + 4];
    return 1;
}

GLint GLAPIENTRY gluProject(GLdouble objX, GLdouble objY, GLdouble objZ,
                            const GLdouble *model, const GLdouble *proj, const GLint *view,
                            GLdouble *winX, GLdouble *winY, GLdouble *winZ)
{
    double o[4] = { objX, objY, objZ, 1.0 }, e[4], c[4];
    transform(model, o, e);
    transform(proj, e, c);
    if (c[3] == 0.0)
        return GL_FALSE;
    for (int i = 0; i < 3; i++)
        c[i] /= c[3];
    *winX = view[0] + (1.0 + c[0]) * view[2] / 2.0;
    *winY = view[1] + (1.0 + c[1]) * view[3] / 2.0;
    *winZ = (1.0 + c[2]) / 2.0;
    return GL_TRUE;
}

/* Window coordinates (z from nearVal to farVal), clip w, back through the
   inverse of proj * model. */
static GLint unproject(double wx, double wy, double wz, double w,
                       const GLdouble *model, const GLdouble *proj, const GLint *view,
                       double nearVal, double farVal, double out[4])
{
    double pm[16], inv[16];
    mul(proj, model, pm);
    if (!invert(pm, inv) || view[2] == 0 || view[3] == 0 || farVal == nearVal)
        return GL_FALSE;
    double in[4] = {
        (wx - view[0]) / view[2] * 2.0 - 1.0,
        (wy - view[1]) / view[3] * 2.0 - 1.0,
        (wz - nearVal) / (farVal - nearVal) * 2.0 - 1.0,
        w };
    transform(inv, in, out);
    return GL_TRUE;
}

GLint GLAPIENTRY gluUnProject(GLdouble winX, GLdouble winY, GLdouble winZ,
                              const GLdouble *model, const GLdouble *proj, const GLint *view,
                              GLdouble *objX, GLdouble *objY, GLdouble *objZ)
{
    double o[4];
    if (!unproject(winX, winY, winZ, 1.0, model, proj, view, 0.0, 1.0, o) || o[3] == 0.0)
        return GL_FALSE;
    *objX = o[0] / o[3];
    *objY = o[1] / o[3];
    *objZ = o[2] / o[3];
    return GL_TRUE;
}

GLint GLAPIENTRY gluUnProject4(GLdouble winX, GLdouble winY, GLdouble winZ, GLdouble clipW,
                               const GLdouble *model, const GLdouble *proj, const GLint *view,
                               GLdouble nearVal, GLdouble farVal,
                               GLdouble *objX, GLdouble *objY, GLdouble *objZ, GLdouble *objW)
{
    double o[4];
    if (!unproject(winX, winY, winZ, clipW, model, proj, view, nearVal, farVal, o))
        return GL_FALSE;
    *objX = o[0];
    *objY = o[1];
    *objZ = o[2];
    *objW = o[3];
    return GL_TRUE;
}

/* ---- strings ----------------------------------------------------------- */

const GLubyte *GLAPIENTRY gluErrorString(GLenum error)
{
    const char *s;
    switch (error) {
    case GL_NO_ERROR:             s = "no error"; break;
    case GL_INVALID_ENUM:
    case GLU_INVALID_ENUM:        s = "invalid enumerant"; break;
    case GL_INVALID_VALUE:
    case GLU_INVALID_VALUE:       s = "invalid value"; break;
    case GL_INVALID_OPERATION:
    case GLU_INVALID_OPERATION:   s = "invalid operation"; break;
    case GL_STACK_OVERFLOW:       s = "stack overflow"; break;
    case GL_STACK_UNDERFLOW:      s = "stack underflow"; break;
    case GL_OUT_OF_MEMORY:
    case GLU_OUT_OF_MEMORY:       s = "out of memory"; break;
    default:                      return NULL;
    }
    return (const GLubyte *)s;
}

/* GLU 1.3, without the tessellator and NURBS (docs/opengl.md). */
const GLubyte *GLAPIENTRY gluGetString(GLenum name)
{
    switch (name) {
    case GLU_VERSION:    return (const GLubyte *)"1.3 LeptOS";
    case GLU_EXTENSIONS: return (const GLubyte *)"";
    }
    return NULL;
}

/* Whether extName is one of the space-separated names in extString. */
GLboolean GLAPIENTRY gluCheckExtension(const GLubyte *extName, const GLubyte *extString)
{
    if (!extName || !extString)
        return GL_FALSE;
    const char *name = (const char *)extName, *p = (const char *)extString;
    size_t n = strlen(name);
    if (n == 0 || strchr(name, ' '))
        return GL_FALSE;
    while (*p) {
        size_t len = strcspn(p, " ");
        if (len == n && !strncmp(p, name, n))
            return GL_TRUE;
        p += len;
        while (*p == ' ')
            p++;
    }
    return GL_FALSE;
}
