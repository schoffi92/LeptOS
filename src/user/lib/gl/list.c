/*
 * Display lists: glNewList, glEndList, glCallList(s), glGenLists,
 * glDeleteLists, glIsList, glListBase.
 *
 * A list is an array of union gl_arg: for each command a header (the
 * opcode, the argument count, whether the last argument is a block of
 * memory the list owns), then its arguments. The entry points record
 * themselves with LIST_SAVE (gl_internal.h); running a list is a switch
 * that calls the entry points again, with list_mode cleared so nothing is
 * recorded twice.
 *
 * What a command reads from client memory is copied when it is recorded:
 * the image of glTexImage2D, glDrawPixels, glBitmap, glPolygonStipple
 * (with the unpack state of that moment, swapped in while it runs), the
 * values of glPixelMap, the names of glCallLists, the control points of
 * glMap1/glMap2. glDrawArrays and glDrawElements are recorded as the
 * glBegin, glColor, ..., glVertex, glEnd they amount to (vertex.c).
 */
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

struct gl_list {
    GLuint name;
    union gl_arg *cmd;
    size_t n, cap;
    struct gl_list *next;   /* hash chain */
};

#define HDR_BLOB 0x80000000u

static unsigned list_hash(GLuint name)
{
    return (name * 2654435761u) >> 24;      /* GL_LIST_HASH = 256 buckets */
}

static struct gl_list *find_list(gl_context *c, GLuint name)
{
    for (struct gl_list *l = c->list_hash[list_hash(name)]; l; l = l->next)
        if (l->name == name)
            return l;
    return NULL;
}

/* Free a list's commands and the memory blocks they own. */
static void free_commands(struct gl_list *l)
{
    for (size_t i = 0; i < l->n; ) {
        GLuint h = l->cmd[i].u;
        size_t n = (h >> 16) & 0x7FFF;
        if ((h & HDR_BLOB) && n)
            free(l->cmd[i + n].p);
        i += 1 + n;
    }
    free(l->cmd);
    l->cmd = NULL;
    l->n = l->cap = 0;
}

static void unlink_list(gl_context *c, struct gl_list *l)
{
    struct gl_list **pp = &c->list_hash[list_hash(l->name)];
    while (*pp != l)
        pp = &(*pp)->next;
    *pp = l->next;
}

static void insert_list(gl_context *c, struct gl_list *l)
{
    unsigned h = list_hash(l->name);
    l->next = c->list_hash[h];
    c->list_hash[h] = l;
}

void gl_list_free_all(gl_context *c)
{
    for (int h = 0; h < GL_LIST_HASH; h++)
        while (c->list_hash[h]) {
            struct gl_list *l = c->list_hash[h];
            c->list_hash[h] = l->next;
            free_commands(l);
            free(l);
        }
    if (c->compiling) {
        free_commands(c->compiling);
        free(c->compiling);
        c->compiling = NULL;
    }
}

/* ---- recording --------------------------------------------------------- */

static union gl_arg *reserve(gl_context *c, size_t n)
{
    struct gl_list *l = c->compiling;
    if (l->n + n > l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 64;
        while (cap < l->n + n)
            cap *= 2;
        union gl_arg *p = realloc(l->cmd, cap * sizeof *p);
        if (!p)
            return NULL;
        l->cmd = p;
        l->cap = cap;
    }
    union gl_arg *at = &l->cmd[l->n];
    l->n += n;
    return at;
}

/* Record op with a[0..n) and, if `blob`, the block as argument n (the
   list owns it from here on, also when recording fails). */
static int save(gl_context *c, int op, int n, const union gl_arg *a, int blob, void *block)
{
    int total = n + (blob ? 1 : 0);
    union gl_arg *p = reserve(c, 1 + (size_t)total);
    if (!p) {
        free(block);
        gl_error(c, GL_OUT_OF_MEMORY);
    } else {
        p[0].u = (GLuint)op | (GLuint)total << 16 | (blob ? HDR_BLOB : 0);
        if (n)
            memcpy(&p[1], a, (size_t)n * sizeof *a);
        if (blob)
            p[1 + n].p = block;
    }
    return c->list_mode == GL_COMPILE;
}

int gl_list_save(gl_context *c, int op, int n, const union gl_arg *a)
{
    return save(c, op, n, a, 0, NULL);
}

int gl_list_save_blob(gl_context *c, int op, int n, const union gl_arg *a,
                      const void *data, size_t bytes)
{
    void *copy = NULL;
    if (data && bytes) {
        copy = malloc(bytes);
        if (!copy) {
            gl_error(c, GL_OUT_OF_MEMORY);
            return c->list_mode == GL_COMPILE;
        }
        memcpy(copy, data, bytes);
    }
    return save(c, op, n, a, 1, copy);
}

/* How many bytes of client memory an image covers, from its start to its
   last element, as the pixel store lays it out. */
static size_t image_bytes(const struct gl_image_ref *im)
{
    if (im->width <= 0 || im->height <= 0)
        return 0;
    const struct gl_pixelstore *st = im->store;
    size_t rows = (size_t)st->skip_rows + (size_t)im->height;
    size_t elems = ((size_t)st->skip_pixels + (size_t)im->width) * (size_t)im->comps;
    size_t last = im->type == GL_BITMAP ? (elems + 7) / 8 : elems * (size_t)im->elem_size;
    return (rows - 1) * im->row_bytes + last;
}

int gl_list_save_image(gl_context *c, int op, int n, const union gl_arg *a,
                       const void *data, int width, int height, GLenum format, GLenum type)
{
    union gl_arg all[16];
    if (n)
        memcpy(all, a, (size_t)n * sizeof *a);
    const struct gl_pixelstore *u = &c->unpack;
    all[n + 0].i = u->row_length;
    all[n + 1].i = u->skip_rows;
    all[n + 2].i = u->skip_pixels;
    all[n + 3].i = u->alignment;
    all[n + 4].i = u->swap_bytes;
    all[n + 5].i = u->lsb_first;
    size_t bytes = 0;
    struct gl_image_ref im;
    if (data && gl_image_setup(&im, data, width, height, format, type, u))
        bytes = image_bytes(&im);
    return gl_list_save_blob(c, op, n + 6, all, bytes ? data : NULL, bytes);
}

/* ---- running ----------------------------------------------------------- */

static void execute(gl_context *c, GLuint name);

/* The unpack state recorded with an image (6 arguments at u). */
static struct gl_pixelstore recorded_unpack(const union gl_arg *u)
{
    struct gl_pixelstore s;
    s.row_length = u[0].i;
    s.skip_rows = u[1].i;
    s.skip_pixels = u[2].i;
    s.alignment = u[3].i;
    s.swap_bytes = (GLboolean)u[4].i;
    s.lsb_first = (GLboolean)u[5].i;
    return s;
}

static void call_lists(gl_context *c, GLsizei n, const GLint *offsets)
{
    for (GLsizei i = 0; i < n; i++)
        execute(c, c->list_base + (GLuint)offsets[i]);
}

static void run(gl_context *c, int op, const union gl_arg *a)
{
    /* Commands that read an image: the unpack state they were recorded
       with, for the time they run. */
    struct gl_pixelstore saved = c->unpack;
    switch (op) {
    case OP_BEGIN: glBegin(a[0].e); break;
    case OP_END: glEnd(); break;
    case OP_VERTEX: glVertex4f(a[0].f, a[1].f, a[2].f, a[3].f); break;
    case OP_COLOR: glColor4f(a[0].f, a[1].f, a[2].f, a[3].f); break;
    case OP_NORMAL: glNormal3f(a[0].f, a[1].f, a[2].f); break;
    case OP_TEXCOORD: glTexCoord4f(a[0].f, a[1].f, a[2].f, a[3].f); break;
    case OP_POINT_PARAMETER: {
        GLfloat p[3] = { a[1].f, a[2].f, a[3].f };
        glPointParameterfvARB(a[0].e, p);
        break;
    }
    case OP_MULTI_TEXCOORD: glMultiTexCoord4fARB(a[0].e, a[1].f, a[2].f, a[3].f, a[4].f); break;
    case OP_ACTIVE_TEXTURE: glActiveTextureARB(a[0].e); break;
    case OP_INDEX: glIndexf(a[0].f); break;
    case OP_EDGE_FLAG: glEdgeFlag((GLboolean)a[0].u); break;
    case OP_RASTER_POS: glRasterPos4f(a[0].f, a[1].f, a[2].f, a[3].f); break;

    case OP_MATRIX_MODE: glMatrixMode(a[0].e); break;
    case OP_LOAD_IDENTITY: glLoadIdentity(); break;
    case OP_LOAD_MATRIX:
    case OP_MULT_MATRIX: {
        float m[16];
        for (int i = 0; i < 16; i++)
            m[i] = a[i].f;
        if (op == OP_LOAD_MATRIX) glLoadMatrixf(m); else glMultMatrixf(m);
        break;
    }
    case OP_PUSH_MATRIX: glPushMatrix(); break;
    case OP_POP_MATRIX: glPopMatrix(); break;
    case OP_TRANSLATE: glTranslatef(a[0].f, a[1].f, a[2].f); break;
    case OP_SCALE: glScalef(a[0].f, a[1].f, a[2].f); break;
    case OP_ROTATE: glRotatef(a[0].f, a[1].f, a[2].f, a[3].f); break;
    case OP_FRUSTUM: glFrustum(a[0].d, a[1].d, a[2].d, a[3].d, a[4].d, a[5].d); break;
    case OP_ORTHO: glOrtho(a[0].d, a[1].d, a[2].d, a[3].d, a[4].d, a[5].d); break;

    case OP_VIEWPORT: glViewport(a[0].i, a[1].i, a[2].i, a[3].i); break;
    case OP_DEPTH_RANGE: glDepthRange(a[0].d, a[1].d); break;
    case OP_SHADE_MODEL: glShadeModel(a[0].e); break;
    case OP_CULL_FACE: glCullFace(a[0].e); break;
    case OP_FRONT_FACE: glFrontFace(a[0].e); break;
    case OP_POLYGON_MODE: glPolygonMode(a[0].e, a[1].e); break;
    case OP_POINT_SIZE: glPointSize(a[0].f); break;
    case OP_LINE_WIDTH: glLineWidth(a[0].f); break;
    case OP_DEPTH_FUNC: glDepthFunc(a[0].e); break;
    case OP_DEPTH_MASK: glDepthMask((GLboolean)a[0].u); break;
    case OP_COLOR_MASK:
        glColorMask((GLboolean)a[0].u, (GLboolean)a[1].u, (GLboolean)a[2].u, (GLboolean)a[3].u);
        break;
    case OP_CLEAR_COLOR: glClearColor(a[0].f, a[1].f, a[2].f, a[3].f); break;
    case OP_CLEAR_DEPTH: glClearDepth(a[0].d); break;
    case OP_CLEAR_STENCIL: glClearStencil(a[0].i); break;
    case OP_CLEAR: glClear(a[0].u); break;
    case OP_DRAW_BUFFER: glDrawBuffer(a[0].e); break;
    case OP_READ_BUFFER: glReadBuffer(a[0].e); break;

    case OP_SCISSOR: glScissor(a[0].i, a[1].i, a[2].i, a[3].i); break;
    case OP_ALPHA_FUNC: glAlphaFunc(a[0].e, a[1].f); break;
    case OP_STENCIL_FUNC: glStencilFunc(a[0].e, a[1].i, a[2].u); break;
    case OP_STENCIL_OP: glStencilOp(a[0].e, a[1].e, a[2].e); break;
    case OP_STENCIL_MASK: glStencilMask(a[0].u); break;
    case OP_BLEND_FUNC: glBlendFunc(a[0].e, a[1].e); break;
    case OP_LOGIC_OP: glLogicOp(a[0].e); break;
    case OP_FOG: {
        float p[4] = { a[1].f, a[2].f, a[3].f, a[4].f };
        glFogfv(a[0].e, p);
        break;
    }
    case OP_POLYGON_OFFSET: glPolygonOffset(a[0].f, a[1].f); break;
    case OP_LINE_STIPPLE: glLineStipple(a[0].i, (GLushort)a[1].u); break;
    case OP_ENABLE: glEnable(a[0].e); break;
    case OP_DISABLE: glDisable(a[0].e); break;
    case OP_HINT: glHint(a[0].e, a[1].e); break;

    case OP_MATERIAL:
    case OP_LIGHT:
    case OP_TEX_PARAMETER:
    case OP_TEX_ENV:
    case OP_TEX_GEN: {
        float p[4] = { a[2].f, a[3].f, a[4].f, a[5].f };
        if (op == OP_MATERIAL) glMaterialfv(a[0].e, a[1].e, p);
        else if (op == OP_LIGHT) glLightfv(a[0].e, a[1].e, p);
        else if (op == OP_TEX_PARAMETER) glTexParameterfv(a[0].e, a[1].e, p);
        else if (op == OP_TEX_ENV) glTexEnvfv(a[0].e, a[1].e, p);
        else glTexGenfv(a[0].e, a[1].e, p);
        break;
    }
    case OP_COLOR_MATERIAL: glColorMaterial(a[0].e, a[1].e); break;
    case OP_LIGHT_MODEL: {
        float p[4] = { a[1].f, a[2].f, a[3].f, a[4].f };
        glLightModelfv(a[0].e, p);
        break;
    }
    case OP_CLIP_PLANE: {
        GLdouble eq[4] = { a[1].d, a[2].d, a[3].d, a[4].d };
        glClipPlane(a[0].e, eq);
        break;
    }

    case OP_PIXEL_TRANSFER: glPixelTransferf(a[0].e, a[1].f); break;
    case OP_PIXEL_ZOOM: glPixelZoom(a[0].f, a[1].f); break;
    case OP_PIXEL_MAPFV: glPixelMapfv(a[0].e, a[1].i, a[2].p); break;
    case OP_PIXEL_MAPUIV: glPixelMapuiv(a[0].e, a[1].i, a[2].p); break;
    case OP_PIXEL_MAPUSV: glPixelMapusv(a[0].e, a[1].i, a[2].p); break;
    case OP_DRAW_PIXELS:
        c->unpack = recorded_unpack(&a[4]);
        glDrawPixels(a[0].i, a[1].i, a[2].e, a[3].e, a[10].p);
        break;
    case OP_COPY_PIXELS: glCopyPixels(a[0].i, a[1].i, a[2].i, a[3].i, a[4].e); break;
    case OP_BITMAP:
        c->unpack = recorded_unpack(&a[6]);
        glBitmap(a[0].i, a[1].i, a[2].f, a[3].f, a[4].f, a[5].f, a[12].p);
        break;
    case OP_POLYGON_STIPPLE:
        c->unpack = recorded_unpack(&a[0]);
        if (a[6].p)
            glPolygonStipple(a[6].p);
        break;
    case OP_ACCUM: glAccum(a[0].e, a[1].f); break;

    case OP_BIND_TEXTURE: glBindTexture(a[0].e, a[1].u); break;
    case OP_PRIORITIZE_TEXTURES: {
        GLsizei n = a[0].i;
        const GLuint *names = a[1].p;
        glPrioritizeTextures(n, names, (const GLclampf *)(names + n));
        break;
    }
    case OP_TEX_IMAGE_1D:
        c->unpack = recorded_unpack(&a[7]);
        glTexImage1D(a[0].e, a[1].i, a[2].i, a[3].i, a[4].i, a[5].e, a[6].e, a[13].p);
        break;
    case OP_TEX_IMAGE_2D:
        c->unpack = recorded_unpack(&a[8]);
        glTexImage2D(a[0].e, a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].e, a[7].e, a[14].p);
        break;
    case OP_TEX_SUB_IMAGE_1D:
        c->unpack = recorded_unpack(&a[6]);
        glTexSubImage1D(a[0].e, a[1].i, a[2].i, a[3].i, a[4].e, a[5].e, a[12].p);
        break;
    case OP_TEX_SUB_IMAGE_2D:
        c->unpack = recorded_unpack(&a[8]);
        glTexSubImage2D(a[0].e, a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].e, a[7].e, a[14].p);
        break;
    case OP_COPY_TEX_IMAGE_1D:
        glCopyTexImage1D(a[0].e, a[1].i, a[2].e, a[3].i, a[4].i, a[5].i, a[6].i);
        break;
    case OP_COPY_TEX_IMAGE_2D:
        glCopyTexImage2D(a[0].e, a[1].i, a[2].e, a[3].i, a[4].i, a[5].i, a[6].i, a[7].i);
        break;
    case OP_COPY_TEX_SUB_IMAGE_1D:
        glCopyTexSubImage1D(a[0].e, a[1].i, a[2].i, a[3].i, a[4].i, a[5].i);
        break;
    case OP_COPY_TEX_SUB_IMAGE_2D:
        glCopyTexSubImage2D(a[0].e, a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i, a[7].i);
        break;

    case OP_CALL_LIST: execute(c, a[0].u); break;
    case OP_CALL_LISTS: call_lists(c, a[0].i, a[1].p); break;
    case OP_LIST_BASE: glListBase(a[0].u); break;

    case OP_PUSH_ATTRIB: glPushAttrib(a[0].u); break;
    case OP_POP_ATTRIB: glPopAttrib(); break;

    case OP_INIT_NAMES: glInitNames(); break;
    case OP_LOAD_NAME: glLoadName(a[0].u); break;
    case OP_PUSH_NAME: glPushName(a[0].u); break;
    case OP_POP_NAME: glPopName(); break;
    case OP_PASS_THROUGH: glPassThrough(a[0].f); break;

    case OP_MAP1: glMap1f(a[0].e, a[1].f, a[2].f, a[3].i, a[4].i, a[5].p); break;
    case OP_MAP2:
        glMap2f(a[0].e, a[1].f, a[2].f, a[3].i, a[4].i, a[5].f, a[6].f, a[7].i, a[8].i, a[9].p);
        break;
    case OP_MAP_GRID1: glMapGrid1f(a[0].i, a[1].f, a[2].f); break;
    case OP_MAP_GRID2: glMapGrid2f(a[0].i, a[1].f, a[2].f, a[3].i, a[4].f, a[5].f); break;
    case OP_EVAL_COORD1: glEvalCoord1f(a[0].f); break;
    case OP_EVAL_COORD2: glEvalCoord2f(a[0].f, a[1].f); break;
    case OP_EVAL_MESH1: glEvalMesh1(a[0].e, a[1].i, a[2].i); break;
    case OP_EVAL_MESH2: glEvalMesh2(a[0].e, a[1].i, a[2].i, a[3].i, a[4].i); break;
    case OP_EVAL_POINT1: glEvalPoint1(a[0].i); break;
    case OP_EVAL_POINT2: glEvalPoint2(a[0].i, a[1].i); break;
    }
    c->unpack = saved;
}

static void execute(gl_context *c, GLuint name)
{
    if (c->list_depth >= LGL_MAX_LIST_NESTING)
        return;                 /* deeper calls are ignored */
    struct gl_list *l = find_list(c, name);
    if (!l)
        return;                 /* no such list: nothing happens */
    GLenum mode = c->list_mode;
    c->list_mode = 0;
    c->list_depth++;
    /* A list may delete or replace itself only through glNewList, which
       is not allowed while one runs (no list holds glNewList), so l and
       its commands stay valid throughout. */
    for (size_t i = 0; i < l->n; ) {
        GLuint h = l->cmd[i].u;
        size_t n = (h >> 16) & 0x7FFF;
        run(c, (int)(h & 0xFFFF), &l->cmd[i + 1]);
        i += 1 + n;
    }
    c->list_depth--;
    c->list_mode = mode;
}

/* ---- the entry points -------------------------------------------------- */

void GLAPIENTRY glNewList(GLuint list, GLenum mode)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (list == 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (c->compiling) { gl_error(c, GL_INVALID_OPERATION); return; }
    struct gl_list *l = calloc(1, sizeof *l);
    if (!l) { gl_error(c, GL_OUT_OF_MEMORY); return; }
    l->name = list;
    c->compiling = l;
    c->list_mode = mode;
}

void GLAPIENTRY glEndList(void)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (!c->compiling) { gl_error(c, GL_INVALID_OPERATION); return; }
    struct gl_list *l = c->compiling;
    c->compiling = NULL;
    c->list_mode = 0;
    /* The list replaces one by its name only now, when it is complete. */
    struct gl_list *old = find_list(c, l->name);
    if (old) {
        unlink_list(c, old);
        free_commands(old);
        free(old);
    }
    insert_list(c, l);
}

void GLAPIENTRY glCallList(GLuint list)
{
    GET_CONTEXT();
    LIST_SAVE(OP_CALL_LIST, AU(list));
    execute(c, list);
}

/* glCallLists: n names of `type`, each added to the list base. */
void GLAPIENTRY glCallLists(GLsizei n, GLenum type, const GLvoid *lists)
{
    GET_CONTEXT();
    if (n < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    int size;
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: size = 1; break;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_2_BYTES: size = 2; break;
    case GL_3_BYTES: size = 3; break;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: case GL_4_BYTES: size = 4; break;
    default: gl_error(c, GL_INVALID_ENUM); return;
    }
    if (n == 0 || !lists)
        return;
    GLint *off = malloc((size_t)n * sizeof *off);
    if (!off) { gl_error(c, GL_OUT_OF_MEMORY); return; }
    const uint8_t *p = lists;
    for (GLsizei i = 0; i < n; i++, p += size) {
        GLint v;
        switch (type) {
        case GL_BYTE:           v = (GLbyte)p[0]; break;
        case GL_UNSIGNED_BYTE:  v = p[0]; break;
        case GL_SHORT:          { GLshort s; memcpy(&s, p, 2); v = s; break; }
        case GL_UNSIGNED_SHORT: { GLushort s; memcpy(&s, p, 2); v = s; break; }
        case GL_INT:            memcpy(&v, p, 4); break;
        case GL_UNSIGNED_INT:   { GLuint u; memcpy(&u, p, 4); v = (GLint)u; break; }
        case GL_FLOAT:          { GLfloat f; memcpy(&f, p, 4); v = (GLint)f; break; }
        /* The n-byte types are big-endian: the first byte is the highest. */
        case GL_2_BYTES:        v = p[0] << 8 | p[1]; break;
        case GL_3_BYTES:        v = p[0] << 16 | p[1] << 8 | p[2]; break;
        default:                v = (GLint)((GLuint)p[0] << 24 | (GLuint)p[1] << 16 | (GLuint)p[2] << 8 | p[3]); break;
        }
        off[i] = v;
    }
    if (c->list_mode) {
        const union gl_arg a[] = { AI(n) };
        int compile_only = gl_list_save_blob(c, OP_CALL_LISTS, 1, a, off, (size_t)n * sizeof *off);
        if (compile_only) {
            free(off);
            return;
        }
    }
    call_lists(c, n, off);
    free(off);
}

/* glGenLists: `range` free names in a row; each becomes an empty list. */
GLuint GLAPIENTRY glGenLists(GLsizei range)
{
    GET_CONTEXT(0);
    OUTSIDE_BEGIN(0);
    if (range < 0) { gl_error(c, GL_INVALID_VALUE); return 0; }
    if (range == 0)
        return 0;
    GLuint first = 1;
    for (GLuint i = 0; i < (GLuint)range; i++) {
        if (first + i == 0) {           /* wrapped: no room */
            gl_error(c, GL_OUT_OF_MEMORY);
            return 0;
        }
        if (find_list(c, first + i)) {
            first = first + i + 1;
            i = (GLuint)-1;             /* start over after the used one */
        }
    }
    for (GLuint i = 0; i < (GLuint)range; i++) {
        struct gl_list *l = calloc(1, sizeof *l);
        if (!l) { gl_error(c, GL_OUT_OF_MEMORY); return 0; }
        l->name = first + i;
        insert_list(c, l);
    }
    return first;
}

void GLAPIENTRY glDeleteLists(GLuint list, GLsizei range)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (range < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    for (int h = 0; h < GL_LIST_HASH; h++) {
        struct gl_list **pp = &c->list_hash[h];
        while (*pp) {
            struct gl_list *l = *pp;
            if (l->name >= list && l->name - list < (GLuint)range) {
                *pp = l->next;
                free_commands(l);
                free(l);
            } else {
                pp = &l->next;
            }
        }
    }
}

GLboolean GLAPIENTRY glIsList(GLuint list)
{
    GET_CONTEXT(GL_FALSE);
    OUTSIDE_BEGIN(GL_FALSE);
    return find_list(c, list) ? GL_TRUE : GL_FALSE;
}

void GLAPIENTRY glListBase(GLuint base)
{
    GET_CONTEXT();
    LIST_SAVE(OP_LIST_BASE, AU(base));
    OUTSIDE_BEGIN();
    c->list_base = base;
}

GLuint gl_list_index(gl_context *c)
{
    return c->compiling ? c->compiling->name : 0;
}
