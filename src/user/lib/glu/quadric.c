/*
 * GLU quadrics: gluSphere, gluCylinder, gluDisk, gluPartialDisk, and the
 * settings a quadric object carries (draw style, normals, orientation,
 * texture coordinates, an error callback).
 *
 * Each shape is drawn with ordinary GL calls (glBegin, glNormal,
 * glTexCoord, glVertex), so it goes into a display list like anything
 * else. The geometry follows the usual GLU conventions, so programs look
 * the same as with other GLUs:
 *
 *   cylinder  along +z from 0 to height, radius from base to top; angle a
 *             of a slice goes clockwise from +y seen from +z:
 *             (r sin a, r cos a, z)
 *   sphere    centred on the origin, poles on the z axis
 *   disk      in the z = 0 plane, facing +z; a partial disk's angles in
 *             degrees, 0 at +y, 90 at +x
 *
 * GLU_OUTSIDE faces wind counter-clockwise seen from outside, with
 * normals pointing out; GLU_INSIDE turns both around.
 */
#include <GL/glu.h>
#include <math.h>
#include <stdlib.h>

struct GLUquadric {
    GLenum draw_style;      /* GLU_FILL, GLU_LINE, GLU_SILHOUETTE, GLU_POINT */
    GLenum normals;         /* GLU_SMOOTH, GLU_FLAT, GLU_NONE */
    GLenum orientation;     /* GLU_OUTSIDE, GLU_INSIDE */
    GLboolean texture;
    void (GLAPIENTRYP error)(GLenum);
};

GLUquadric *GLAPIENTRY gluNewQuadric(void)
{
    GLUquadric *q = malloc(sizeof *q);
    if (!q)
        return NULL;
    q->draw_style = GLU_FILL;
    q->normals = GLU_SMOOTH;
    q->orientation = GLU_OUTSIDE;
    q->texture = GL_FALSE;
    q->error = NULL;
    return q;
}

void GLAPIENTRY gluDeleteQuadric(GLUquadric *q)
{
    free(q);
}

static void report(GLUquadric *q, GLenum e)
{
    if (q->error)
        q->error(e);
}

void GLAPIENTRY gluQuadricCallback(GLUquadric *q, GLenum which, _GLUfuncptr fn)
{
    if (which != GLU_ERROR)
        return;
    q->error = (void (GLAPIENTRYP)(GLenum))fn;
}

void GLAPIENTRY gluQuadricDrawStyle(GLUquadric *q, GLenum style)
{
    if (style != GLU_FILL && style != GLU_LINE && style != GLU_SILHOUETTE && style != GLU_POINT) {
        report(q, GLU_INVALID_ENUM);
        return;
    }
    q->draw_style = style;
}

void GLAPIENTRY gluQuadricNormals(GLUquadric *q, GLenum normals)
{
    if (normals != GLU_SMOOTH && normals != GLU_FLAT && normals != GLU_NONE) {
        report(q, GLU_INVALID_ENUM);
        return;
    }
    q->normals = normals;
}

void GLAPIENTRY gluQuadricOrientation(GLUquadric *q, GLenum orientation)
{
    if (orientation != GLU_OUTSIDE && orientation != GLU_INSIDE) {
        report(q, GLU_INVALID_ENUM);
        return;
    }
    q->orientation = orientation;
}

void GLAPIENTRY gluQuadricTexture(GLUquadric *q, GLboolean texture)
{
    q->texture = texture ? GL_TRUE : GL_FALSE;
}

/* A normal, turned around for GLU_INSIDE; none with GLU_NONE. */
static void normal(const GLUquadric *q, double x, double y, double z)
{
    if (q->normals == GLU_NONE)
        return;
    double l = sqrt(x * x + y * y + z * z);
    if (l == 0.0)
        l = 1.0;
    if (q->orientation == GLU_INSIDE)
        l = -l;
    glNormal3d(x / l, y / l, z / l);
}

static void tex(const GLUquadric *q, double s, double t)
{
    if (q->texture)
        glTexCoord2d(s, t);
}

/* ---- the cylinder ------------------------------------------------------ */

/* A point of the cylinder's grid: slice j, stack i; its normal (with the
   one of the middle of the face for GLU_FLAT). */
struct cyl {
    const GLUquadric *q;
    double base, top, height, nz;
    int slices, stacks;
};

static void cyl_vertex(const struct cyl *c, int j, int i, double flat_j)
{
    double a = 2.0 * M_PI * j / c->slices;
    double na = c->q->normals == GLU_FLAT ? 2.0 * M_PI * flat_j / c->slices : a;
    double r = c->base + (c->top - c->base) * i / c->stacks;
    normal(c->q, sin(na), cos(na), c->nz);
    tex(c->q, 1.0 - (double)j / c->slices, (double)i / c->stacks);
    glVertex3d(r * sin(a), r * cos(a), c->height * i / c->stacks);
}

void GLAPIENTRY gluCylinder(GLUquadric *q, GLdouble base, GLdouble top, GLdouble height,
                            GLint slices, GLint stacks)
{
    if (slices < 2 || stacks < 1 || base < 0.0 || top < 0.0 || height < 0.0) {
        report(q, GLU_INVALID_VALUE);
        return;
    }
    /* The side slopes in by (base - top) over height: so does the normal. */
    struct cyl c = { q, base, top, height, height != 0.0 ? (base - top) / height : 0.0,
                     slices, stacks };
    int out = q->orientation == GLU_OUTSIDE;
    switch (q->draw_style) {
    case GLU_FILL:
        for (int i = 0; i < stacks; i++) {
            glBegin(GL_QUAD_STRIP);
            for (int j = 0; j <= slices; j++) {
                double fj = j ? j - 0.5 : 0.5;
                cyl_vertex(&c, j, out ? i : i + 1, fj);
                cyl_vertex(&c, j, out ? i + 1 : i, fj);
            }
            glEnd();
        }
        break;
    case GLU_POINT:
        glBegin(GL_POINTS);
        for (int i = 0; i <= stacks; i++)
            for (int j = 0; j < slices; j++)
                cyl_vertex(&c, j, i, j);
        glEnd();
        break;
    default:                                         /* GLU_LINE, GLU_SILHOUETTE */
        if (q->draw_style == GLU_LINE)
            for (int i = 0; i <= stacks; i++) {     /* the rings */
                glBegin(GL_LINE_LOOP);
                for (int j = 0; j < slices; j++)
                    cyl_vertex(&c, j, i, j);
                glEnd();
            }
        for (int j = 0; j < slices; j++) {          /* the lines along it */
            glBegin(GL_LINE_STRIP);
            for (int i = 0; i <= stacks; i++)
                cyl_vertex(&c, j, i, j);
            glEnd();
        }
        break;
    }
}

/* ---- the sphere -------------------------------------------------------- */

struct sph {
    const GLUquadric *q;
    double radius;
    int slices, stacks;
};

/* Slice j (angle around z), stack i (0 at the +z pole). */
static void sph_vertex(const struct sph *s, int j, int i, double flat_j, double flat_i)
{
    double a = 2.0 * M_PI * j / s->slices, rho = M_PI * i / s->stacks;
    double x = sin(a) * sin(rho), y = cos(a) * sin(rho), z = cos(rho);
    if (s->q->normals == GLU_FLAT) {
        double fa = 2.0 * M_PI * flat_j / s->slices, fr = M_PI * flat_i / s->stacks;
        normal(s->q, sin(fa) * sin(fr), cos(fa) * sin(fr), cos(fr));
    } else {
        normal(s->q, x, y, z);
    }
    tex(s->q, 1.0 - (double)j / s->slices, 1.0 - (double)i / s->stacks);
    glVertex3d(s->radius * x, s->radius * y, s->radius * z);
}

void GLAPIENTRY gluSphere(GLUquadric *q, GLdouble radius, GLint slices, GLint stacks)
{
    if (slices < 2 || stacks < 1 || radius < 0.0) {
        report(q, GLU_INVALID_VALUE);
        return;
    }
    struct sph s = { q, radius, slices, stacks };
    int out = q->orientation == GLU_OUTSIDE;
    switch (q->draw_style) {
    case GLU_FILL:
        for (int i = 0; i < stacks; i++) {
            glBegin(GL_QUAD_STRIP);
            for (int j = 0; j <= slices; j++) {
                double fj = j ? j - 0.5 : 0.5, fi = i + 0.5;
                sph_vertex(&s, j, out ? i + 1 : i, fj, fi);     /* lower first, outside */
                sph_vertex(&s, j, out ? i : i + 1, fj, fi);
            }
            glEnd();
        }
        break;
    case GLU_POINT:
        glBegin(GL_POINTS);
        sph_vertex(&s, 0, 0, 0, 0);
        for (int i = 1; i < stacks; i++)
            for (int j = 0; j < slices; j++)
                sph_vertex(&s, j, i, j, i);
        sph_vertex(&s, 0, stacks, 0, stacks);
        glEnd();
        break;
    default:                                         /* GLU_LINE, GLU_SILHOUETTE */
        for (int i = 1; i < stacks; i++) {          /* the parallels */
            glBegin(GL_LINE_LOOP);
            for (int j = 0; j < slices; j++)
                sph_vertex(&s, j, i, j, i);
            glEnd();
        }
        for (int j = 0; j < slices; j++) {          /* the meridians */
            glBegin(GL_LINE_STRIP);
            for (int i = 0; i <= stacks; i++)
                sph_vertex(&s, j, i, j, i);
            glEnd();
        }
        break;
    }
}

/* ---- disks ------------------------------------------------------------- */

struct disk {
    const GLUquadric *q;
    double inner, outer, start, sweep;  /* radians */
    int slices, loops;
};

/* Slice j (angle), loop i (0 at the outer edge). */
static void disk_vertex(const struct disk *d, int j, int i)
{
    double a = d->start + d->sweep * j / d->slices;
    double r = d->outer - (d->outer - d->inner) * i / d->loops;
    double x = r * sin(a), y = r * cos(a);
    normal(d->q, 0, 0, 1);
    tex(d->q, (x / d->outer + 1.0) / 2.0, (y / d->outer + 1.0) / 2.0);
    glVertex3d(x, y, 0.0);
}

void GLAPIENTRY gluPartialDisk(GLUquadric *q, GLdouble inner, GLdouble outer, GLint slices,
                               GLint loops, GLdouble start, GLdouble sweep)
{
    if (slices < 2 || loops < 1 || outer <= 0.0 || inner < 0.0 || inner > outer) {
        report(q, GLU_INVALID_VALUE);
        return;
    }
    if (sweep < -360.0) sweep = -360.0;
    if (sweep > 360.0) sweep = 360.0;
    int full = sweep == 360.0 || sweep == -360.0;
    struct disk d = { q, inner, outer, start * M_PI / 180.0, sweep * M_PI / 180.0, slices, loops };
    int out = q->orientation == GLU_OUTSIDE;
    /* A full circle's last slice is its first: loops close by themselves. */
    int ends = full ? slices - 1 : slices;
    switch (q->draw_style) {
    case GLU_FILL:
        for (int i = 0; i < loops; i++) {
            glBegin(GL_QUAD_STRIP);
            for (int j = 0; j <= slices; j++) {
                disk_vertex(&d, j, out ? i : i + 1);
                disk_vertex(&d, j, out ? i + 1 : i);
            }
            glEnd();
        }
        break;
    case GLU_POINT:
        glBegin(GL_POINTS);
        for (int i = 0; i <= loops; i++)
            for (int j = 0; j <= ends; j++)
                disk_vertex(&d, j, i);
        glEnd();
        break;
    case GLU_LINE:
        for (int i = 0; i <= loops; i++) {          /* the rings */
            if (i == loops && inner == 0.0)
                break;
            glBegin(full ? GL_LINE_LOOP : GL_LINE_STRIP);
            for (int j = 0; j <= ends; j++)
                disk_vertex(&d, j, i);
            glEnd();
        }
        for (int j = 0; j <= ends; j++) {           /* the spokes */
            glBegin(GL_LINE_STRIP);
            for (int i = 0; i <= loops; i++)
                disk_vertex(&d, j, i);
            glEnd();
        }
        break;
    default:                                         /* GLU_SILHOUETTE: the outline */
        for (int i = 0; i <= loops; i += loops) {
            if (i == loops && inner == 0.0)
                break;
            glBegin(full ? GL_LINE_LOOP : GL_LINE_STRIP);
            for (int j = 0; j <= ends; j++)
                disk_vertex(&d, j, i);
            glEnd();
        }
        if (!full)
            for (int j = 0; j <= slices; j += slices) {
                glBegin(GL_LINE_STRIP);
                for (int i = 0; i <= loops; i++)
                    disk_vertex(&d, j, i);
                glEnd();
            }
        break;
    }
}

void GLAPIENTRY gluDisk(GLUquadric *q, GLdouble inner, GLdouble outer, GLint slices, GLint loops)
{
    gluPartialDisk(q, inner, outer, slices, loops, 0.0, 360.0);
}
