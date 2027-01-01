/*
 * Pixel rectangles and the raster position.
 *
 *   glRasterPos     a point through the vertex pipeline: where in the
 *                   window the next glDrawPixels or glBitmap goes, with
 *                   the colour and depth its fragments get. Outside the
 *                   view volume it is invalid, and they draw nothing.
 *   glDrawPixels    a rectangle from memory: each pixel a fragment (or
 *                   glPixelZoom times as many), through the per-fragment
 *                   operations
 *   glBitmap        a 1-bit image: fragments of the raster colour where
 *                   a bit is set; then the raster position moves on (how
 *                   text is drawn with bitmap fonts)
 *   glReadPixels    a rectangle of the framebuffer into memory
 *   glCopyPixels    one part of the framebuffer onto another
 *
 * Also the pixel store, pixel transfer and pixel map state they use, and
 * the polygon stipple pattern (a 32 x 32 bitmap).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

/* ---- the raster position ----------------------------------------------- */

static void raster_pos(float x, float y, float z, float w)
{
    GET_CONTEXT();
    LIST_SAVE(OP_RASTER_POS, AF(x), AF(y), AF(z), AF(w));
    OUTSIDE_BEGIN();
    float p[4] = { x, y, z, w };
    struct gl_vertex v;
    gl_transform_vertex(c, p, &v);
    if (v.clipmask) {
        c->raster_valid = GL_FALSE;
        return;
    }
    gl_viewport_transform(c, &v);
    c->raster_pos[0] = v.win[0];
    c->raster_pos[1] = v.win[1];
    c->raster_pos[2] = v.win[2];
    c->raster_pos[3] = v.clip[3];
    memcpy(c->raster_color, &v.attr[A_R], sizeof c->raster_color);
    for (int u = 0, n = gl_units_used(c); u < n; u++)
        memcpy(c->unit[u].raster_tex, &v.attr[A_TEX(u)], sizeof c->unit[u].raster_tex);
    c->raster_distance = v.attr[A_FOG];
    c->raster_valid = GL_TRUE;
    if (c->render_mode == GL_SELECT)
        gl_select_hit(c, v.win[2]);
}

void GLAPIENTRY glRasterPos2d(GLdouble x, GLdouble y) { raster_pos((float)x, (float)y, 0, 1); }
void GLAPIENTRY glRasterPos2f(GLfloat x, GLfloat y) { raster_pos(x, y, 0, 1); }
void GLAPIENTRY glRasterPos2i(GLint x, GLint y) { raster_pos((float)x, (float)y, 0, 1); }
void GLAPIENTRY glRasterPos2s(GLshort x, GLshort y) { raster_pos(x, y, 0, 1); }
void GLAPIENTRY glRasterPos3d(GLdouble x, GLdouble y, GLdouble z) { raster_pos((float)x, (float)y, (float)z, 1); }
void GLAPIENTRY glRasterPos3f(GLfloat x, GLfloat y, GLfloat z) { raster_pos(x, y, z, 1); }
void GLAPIENTRY glRasterPos3i(GLint x, GLint y, GLint z) { raster_pos((float)x, (float)y, (float)z, 1); }
void GLAPIENTRY glRasterPos3s(GLshort x, GLshort y, GLshort z) { raster_pos(x, y, z, 1); }
void GLAPIENTRY glRasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { raster_pos((float)x, (float)y, (float)z, (float)w); }
void GLAPIENTRY glRasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { raster_pos(x, y, z, w); }
void GLAPIENTRY glRasterPos4i(GLint x, GLint y, GLint z, GLint w) { raster_pos((float)x, (float)y, (float)z, (float)w); }
void GLAPIENTRY glRasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w) { raster_pos(x, y, z, w); }
void GLAPIENTRY glRasterPos2dv(const GLdouble *v) { raster_pos((float)v[0], (float)v[1], 0, 1); }
void GLAPIENTRY glRasterPos2fv(const GLfloat *v) { raster_pos(v[0], v[1], 0, 1); }
void GLAPIENTRY glRasterPos2iv(const GLint *v) { raster_pos((float)v[0], (float)v[1], 0, 1); }
void GLAPIENTRY glRasterPos2sv(const GLshort *v) { raster_pos(v[0], v[1], 0, 1); }
void GLAPIENTRY glRasterPos3dv(const GLdouble *v) { raster_pos((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glRasterPos3fv(const GLfloat *v) { raster_pos(v[0], v[1], v[2], 1); }
void GLAPIENTRY glRasterPos3iv(const GLint *v) { raster_pos((float)v[0], (float)v[1], (float)v[2], 1); }
void GLAPIENTRY glRasterPos3sv(const GLshort *v) { raster_pos(v[0], v[1], v[2], 1); }
void GLAPIENTRY glRasterPos4dv(const GLdouble *v) { raster_pos((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glRasterPos4fv(const GLfloat *v) { raster_pos(v[0], v[1], v[2], v[3]); }
void GLAPIENTRY glRasterPos4iv(const GLint *v) { raster_pos((float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void GLAPIENTRY glRasterPos4sv(const GLshort *v) { raster_pos(v[0], v[1], v[2], v[3]); }

/* ---- pixel store, transfer, zoom, maps --------------------------------- */

static void pixel_store(GLenum pname, GLint v)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    int pack = pname >= GL_PACK_SWAP_BYTES && pname <= GL_PACK_ALIGNMENT;
    struct gl_pixelstore *s = pack ? &c->pack : &c->unpack;
    switch (pname) {
    case GL_PACK_SWAP_BYTES:  case GL_UNPACK_SWAP_BYTES:  s->swap_bytes = v != 0; return;
    case GL_PACK_LSB_FIRST:   case GL_UNPACK_LSB_FIRST:   s->lsb_first = v != 0; return;
    case GL_PACK_ROW_LENGTH:  case GL_UNPACK_ROW_LENGTH:
    case GL_PACK_SKIP_ROWS:   case GL_UNPACK_SKIP_ROWS:
    case GL_PACK_SKIP_PIXELS: case GL_UNPACK_SKIP_PIXELS:
        if (v < 0) { gl_error(c, GL_INVALID_VALUE); return; }
        if (pname == GL_PACK_ROW_LENGTH || pname == GL_UNPACK_ROW_LENGTH) s->row_length = v;
        else if (pname == GL_PACK_SKIP_ROWS || pname == GL_UNPACK_SKIP_ROWS) s->skip_rows = v;
        else s->skip_pixels = v;
        return;
    case GL_PACK_ALIGNMENT: case GL_UNPACK_ALIGNMENT:
        if (v != 1 && v != 2 && v != 4 && v != 8) { gl_error(c, GL_INVALID_VALUE); return; }
        s->alignment = v;
        return;
    }
    gl_error(c, GL_INVALID_ENUM);
}

void GLAPIENTRY glPixelStorei(GLenum pname, GLint param) { pixel_store(pname, param); }
void GLAPIENTRY glPixelStoref(GLenum pname, GLfloat param) { pixel_store(pname, (GLint)lrintf(param)); }

void GLAPIENTRY glPixelTransferf(GLenum pname, GLfloat v)
{
    GET_CONTEXT();
    LIST_SAVE(OP_PIXEL_TRANSFER, AE(pname), AF(v));
    OUTSIDE_BEGIN();
    switch (pname) {
    case GL_MAP_COLOR:    c->map_color = v != 0.0f; break;
    case GL_MAP_STENCIL:  c->map_stencil = v != 0.0f; break;
    case GL_INDEX_SHIFT:  c->index_shift = (GLint)v; break;
    case GL_INDEX_OFFSET: c->index_offset = (GLint)v; break;
    case GL_RED_SCALE:    c->red_scale = v; break;
    case GL_RED_BIAS:     c->red_bias = v; break;
    case GL_GREEN_SCALE:  c->green_scale = v; break;
    case GL_GREEN_BIAS:   c->green_bias = v; break;
    case GL_BLUE_SCALE:   c->blue_scale = v; break;
    case GL_BLUE_BIAS:    c->blue_bias = v; break;
    case GL_ALPHA_SCALE:  c->alpha_scale = v; break;
    case GL_ALPHA_BIAS:   c->alpha_bias = v; break;
    case GL_DEPTH_SCALE:  c->depth_scale = v; break;
    case GL_DEPTH_BIAS:   c->depth_bias = v; break;
    default: gl_error(c, GL_INVALID_ENUM);
    }
}

void GLAPIENTRY glPixelTransferi(GLenum pname, GLint v) { glPixelTransferf(pname, (GLfloat)v); }

void GLAPIENTRY glPixelZoom(GLfloat x, GLfloat y)
{
    GET_CONTEXT();
    LIST_SAVE(OP_PIXEL_ZOOM, AF(x), AF(y));
    OUTSIDE_BEGIN();
    c->zoom_x = x;
    c->zoom_y = y;
}

/* The RGBA maps are kept; the colour-index and stencil maps are accepted
   and do nothing (there is no colour-index mode). */
static int rgba_map(GLenum map)
{
    switch (map) {
    case GL_PIXEL_MAP_R_TO_R: return 0;
    case GL_PIXEL_MAP_G_TO_G: return 1;
    case GL_PIXEL_MAP_B_TO_B: return 2;
    case GL_PIXEL_MAP_A_TO_A: return 3;
    }
    return -1;
}

static int pixel_map_ok(gl_context *c, GLenum map, GLsizei size)
{
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) {
        gl_error(c, GL_INVALID_ENUM);
        return 0;
    }
    if (size < 1 || size > GL_MAX_PIXEL_MAP || (size & (size - 1))) {
        gl_error(c, GL_INVALID_VALUE);
        return 0;
    }
    return 1;
}

void GLAPIENTRY glPixelMapfv(GLenum map, GLsizei size, const GLfloat *values)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(map), AI(size) };
        size_t bytes = size > 0 && size <= GL_MAX_PIXEL_MAP ? (size_t)size * sizeof *values : 0;
        if (gl_list_save_blob(c, OP_PIXEL_MAPFV, 2, a, values, bytes)) return;
    }
    OUTSIDE_BEGIN();
    if (!pixel_map_ok(c, map, size)) return;
    int m = rgba_map(map);
    if (m < 0) return;
    for (GLsizei i = 0; i < size; i++)
        c->pixel_map[m][i] = gl_clampf(values[i]);
    c->pixel_map_size[m] = size;
}

void GLAPIENTRY glPixelMapuiv(GLenum map, GLsizei size, const GLuint *values)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(map), AI(size) };
        size_t bytes = size > 0 && size <= GL_MAX_PIXEL_MAP ? (size_t)size * sizeof *values : 0;
        if (gl_list_save_blob(c, OP_PIXEL_MAPUIV, 2, a, values, bytes)) return;
    }
    OUTSIDE_BEGIN();
    if (!pixel_map_ok(c, map, size)) return;
    int m = rgba_map(map);
    if (m < 0) return;
    for (GLsizei i = 0; i < size; i++)
        c->pixel_map[m][i] = (float)(values[i] / 4294967295.0);
    c->pixel_map_size[m] = size;
}

void GLAPIENTRY glPixelMapusv(GLenum map, GLsizei size, const GLushort *values)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AE(map), AI(size) };
        size_t bytes = size > 0 && size <= GL_MAX_PIXEL_MAP ? (size_t)size * sizeof *values : 0;
        if (gl_list_save_blob(c, OP_PIXEL_MAPUSV, 2, a, values, bytes)) return;
    }
    OUTSIDE_BEGIN();
    if (!pixel_map_ok(c, map, size)) return;
    int m = rgba_map(map);
    if (m < 0) return;
    for (GLsizei i = 0; i < size; i++)
        c->pixel_map[m][i] = values[i] / 65535.0f;
    c->pixel_map_size[m] = size;
}

void GLAPIENTRY glGetPixelMapfv(GLenum map, GLfloat *values)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    int m = rgba_map(map);
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) { gl_error(c, GL_INVALID_ENUM); return; }
    if (m < 0) { values[0] = 0; return; }
    for (int i = 0; i < c->pixel_map_size[m]; i++)
        values[i] = c->pixel_map[m][i];
}

void GLAPIENTRY glGetPixelMapuiv(GLenum map, GLuint *values)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    int m = rgba_map(map);
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) { gl_error(c, GL_INVALID_ENUM); return; }
    if (m < 0) { values[0] = 0; return; }
    for (int i = 0; i < c->pixel_map_size[m]; i++)
        values[i] = (GLuint)(c->pixel_map[m][i] * 4294967295.0);
}

void GLAPIENTRY glGetPixelMapusv(GLenum map, GLushort *values)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    int m = rgba_map(map);
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) { gl_error(c, GL_INVALID_ENUM); return; }
    if (m < 0) { values[0] = 0; return; }
    for (int i = 0; i < c->pixel_map_size[m]; i++)
        values[i] = (GLushort)(c->pixel_map[m][i] * 65535.0f + 0.5f);
}

/* ---- drawing rectangles ------------------------------------------------ */

/* The window pixels source column i covers with zoom z, from x0: those
   whose centres fall in [x0 + i z, x0 + (i + 1) z). */
static void zoom_span(float x0, float z, int i, int *from, int *to)
{
    float a = x0 + (float)i * z, b = x0 + (float)(i + 1) * z;
    if (a > b) { float t = a; a = b; b = t; }
    *from = (int)ceilf(a - 0.5f);
    *to = (int)ceilf(b - 0.5f);         /* exclusive */
}

/* A fragment at (x, y) from a pixel rectangle: the raster position's
   texture coordinates and distance, the given colour and depth. */
static void rect_fragment(gl_context *c, int x, int y, float z, const float rgba[4])
{
    if (x < 0 || y < 0 || x >= c->width || y >= c->height)
        return;
    float attr[A_COUNT];
    memcpy(&attr[A_R], rgba, 4 * sizeof(float));
    for (int u = 0, n = gl_units_used(c); u < n; u++)
        memcpy(&attr[A_TEX(u)], c->unit[u].raster_tex, 4 * sizeof(float));
    attr[A_FOG] = c->raster_distance;
    gl_fragment(c, x, y, z, attr, NULL);
}

/* Draw a w x h rectangle at the raster position; pixel(i, j) gives each
   source pixel: an RGBA colour, a depth (in [0]) or a stencil value. */
typedef void (*pixel_fn)(void *ctx, int i, int j, float out[4]);

static void draw_rect(gl_context *c, int w, int h, GLenum format, pixel_fn pixel, void *pctx)
{
    float x0 = c->raster_pos[0], y0 = c->raster_pos[1];
    for (int j = 0; j < h; j++) {
        int ya, yb;
        zoom_span(y0, c->zoom_y, j, &ya, &yb);
        if (ya == yb)
            continue;
        for (int i = 0; i < w; i++) {
            int xa, xb;
            zoom_span(x0, c->zoom_x, i, &xa, &xb);
            if (xa == xb)
                continue;
            float v[4];
            pixel(pctx, i, j, v);
            for (int y = ya; y < yb; y++)
                for (int x = xa; x < xb; x++) {
                    if (format == GL_STENCIL_INDEX) {
                        int bx0, by0, bx1, by1;
                        if (!c->stencil || !gl_scissor_box(c, &bx0, &by0, &bx1, &by1) ||
                            x < bx0 || y < by0 || x > bx1 || y > by1)
                            continue;
                        uint8_t *s = &c->stencil[(size_t)y * c->width + x];
                        uint8_t m = (uint8_t)c->stencil_write_mask;
                        *s = (uint8_t)((*s & ~m) | ((int)v[0] & m));
                    } else if (format == GL_DEPTH_COMPONENT) {
                        float z = v[0] * c->depth_scale + c->depth_bias;
                        rect_fragment(c, x, y, z, c->raster_color);
                    } else {
                        rect_fragment(c, x, y, c->raster_pos[2], v);
                    }
                }
        }
    }
}

struct mem_src {
    gl_context *c;
    struct gl_image_ref im;
};

static void mem_pixel(void *p, int i, int j, float out[4])
{
    struct mem_src *m = p;
    gl_image_read(&m->im, i, j, out);
    if (m->im.format != GL_DEPTH_COMPONENT && m->im.format != GL_STENCIL_INDEX)
        gl_pixel_transfer(m->c, out);
}

void GLAPIENTRY glDrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type,
                             const GLvoid *pixels)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AI(width), AI(height), AE(format), AE(type) };
        if (gl_list_save_image(c, OP_DRAW_PIXELS, 4, a, pixels, width, height, format, type)) return;
    }
    OUTSIDE_BEGIN();
    if (width < 0 || height < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!gl_format_components(format) || !gl_type_valid(type) ||
        (type == GL_BITMAP && format != GL_STENCIL_INDEX && format != GL_COLOR_INDEX)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (format == GL_COLOR_INDEX || (format == GL_STENCIL_INDEX && !c->stencil)) {
        gl_error(c, GL_INVALID_OPERATION);  /* no colour-index mode; no stencil buffer */
        return;
    }
    if (gl_feedback_raster(c, GL_DRAW_PIXEL_TOKEN) || !c->raster_valid || !pixels)
        return;
    struct mem_src m = { c, { 0 } };
    if (!gl_image_setup(&m.im, pixels, width, height, format, type, &c->unpack))
        return;
    draw_rect(c, width, height, format, mem_pixel, &m);
}

struct buf_src {
    gl_context *c;
    int x, y;
    GLenum type;
};

static void buf_pixel(void *p, int i, int j, float out[4])
{
    struct buf_src *b = p;
    gl_context *c = b->c;
    int x = b->x + i, y = b->y + j;
    out[0] = out[1] = out[2] = 0;
    out[3] = 1;
    if (x < 0 || y < 0 || x >= c->width || y >= c->height)
        return;
    size_t at = (size_t)y * c->width + x;
    if (b->type == GL_DEPTH)
        out[0] = c->depth ? c->depth[at] : 1.0f;
    else if (b->type == GL_STENCIL)
        out[0] = c->stencil ? c->stencil[at] : 0;
    else {
        gl_unpack_color(c->color[at], out);
        gl_pixel_transfer(c, out);
    }
}

struct copy_src {
    float *px;
    int w;
};

static void copy_pixel(void *p, int i, int j, float out[4])
{
    struct copy_src *cs = p;
    memcpy(out, &cs->px[((size_t)j * cs->w + i) * 4], 4 * sizeof(float));
}

void GLAPIENTRY glCopyPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum type)
{
    GET_CONTEXT();
    LIST_SAVE(OP_COPY_PIXELS, AI(x), AI(y), AI(width), AI(height), AE(type));
    OUTSIDE_BEGIN();
    if (width < 0 || height < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (type != GL_COLOR && type != GL_DEPTH && type != GL_STENCIL) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if ((type == GL_DEPTH && !c->depth) || (type == GL_STENCIL && !c->stencil)) {
        gl_error(c, GL_INVALID_OPERATION);
        return;
    }
    if (gl_feedback_raster(c, GL_COPY_PIXEL_TOKEN) || !c->raster_valid || !width || !height)
        return;
    /* Copy the source out first: it may overlap where it goes. */
    size_t n = (size_t)width * height;
    struct copy_src cs = { malloc(n * 4 * sizeof(float)), width };
    if (!cs.px) { gl_error(c, GL_OUT_OF_MEMORY); return; }
    struct buf_src b = { c, x, y, type };
    for (int j = 0; j < height; j++)
        for (int i = 0; i < width; i++)
            buf_pixel(&b, i, j, &cs.px[((size_t)j * width + i) * 4]);
    GLenum format = type == GL_DEPTH ? GL_DEPTH_COMPONENT : type == GL_STENCIL ? GL_STENCIL_INDEX : GL_RGBA;
    draw_rect(c, width, height, format, copy_pixel, &cs);
    free(cs.px);
}

/* ---- reading ----------------------------------------------------------- */

void GLAPIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,
                             GLenum type, GLvoid *pixels)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (width < 0 || height < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!gl_format_components(format) || !gl_type_valid(type) ||
        (type == GL_BITMAP && format != GL_STENCIL_INDEX && format != GL_COLOR_INDEX)) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (format == GL_COLOR_INDEX || (format == GL_STENCIL_INDEX && !c->stencil) ||
        (format == GL_DEPTH_COMPONENT && !c->depth)) {
        gl_error(c, GL_INVALID_OPERATION);
        return;
    }
    if (!pixels)
        return;
    struct gl_image_ref im;
    if (!gl_image_setup(&im, pixels, width, height, format, type, &c->pack))
        return;
    GLenum btype = format == GL_DEPTH_COMPONENT ? GL_DEPTH : format == GL_STENCIL_INDEX ? GL_STENCIL : GL_COLOR;
    struct buf_src b = { c, x, y, btype };
    for (int j = 0; j < height; j++)
        for (int i = 0; i < width; i++) {
            float v[4];
            /* Outside the window the values are undefined: zeros here. */
            buf_pixel(&b, i, j, v);
            if (format == GL_DEPTH_COMPONENT)
                v[0] = gl_clampf(v[0] * c->depth_scale + c->depth_bias);
            gl_image_write(&im, i, j, v);
        }
}

/* ---- bitmaps ----------------------------------------------------------- */

void GLAPIENTRY glBitmap(GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig,
                         GLfloat xmove, GLfloat ymove, const GLubyte *bitmap)
{
    GET_CONTEXT();
    if (c->list_mode) {
        const union gl_arg a[] = { AI(width), AI(height), AF(xorig), AF(yorig), AF(xmove), AF(ymove) };
        if (gl_list_save_image(c, OP_BITMAP, 6, a, bitmap, width, height, GL_COLOR_INDEX, GL_BITMAP)) return;
    }
    OUTSIDE_BEGIN();
    if (width < 0 || height < 0) { gl_error(c, GL_INVALID_VALUE); return; }
    if (!c->raster_valid)
        return;
    if (gl_feedback_raster(c, GL_BITMAP_TOKEN)) {
        /* Nothing drawn; the raster position still moves. */
    } else if (bitmap && width && height) {
        struct gl_image_ref im;
        if (gl_image_setup(&im, bitmap, width, height, GL_COLOR_INDEX, GL_BITMAP, &c->unpack)) {
            int x0 = (int)floorf(c->raster_pos[0] - xorig);
            int y0 = (int)floorf(c->raster_pos[1] - yorig);
            for (int j = 0; j < height; j++)
                for (int i = 0; i < width; i++) {
                    float v[4];
                    gl_image_read(&im, i, j, v);
                    if (v[0] != 0.0f)
                        rect_fragment(c, x0 + i, y0 + j, c->raster_pos[2], c->raster_color);
                }
        }
    }
    c->raster_pos[0] += xmove;
    c->raster_pos[1] += ymove;
}

/* ---- polygon stipple --------------------------------------------------- */

void GLAPIENTRY glPolygonStipple(const GLubyte *mask)
{
    GET_CONTEXT();
    if (c->list_mode &&
        gl_list_save_image(c, OP_POLYGON_STIPPLE, 0, NULL, mask, 32, 32, GL_COLOR_INDEX, GL_BITMAP))
        return;
    OUTSIDE_BEGIN();
    struct gl_image_ref im;
    if (!mask || !gl_image_setup(&im, mask, 32, 32, GL_COLOR_INDEX, GL_BITMAP, &c->unpack))
        return;
    for (int j = 0; j < 32; j++) {
        uint32_t row = 0;
        for (int i = 0; i < 32; i++) {
            float v[4];
            gl_image_read(&im, i, j, v);
            if (v[0] != 0.0f)
                row |= 0x80000000u >> i;
        }
        c->poly_stipple_mask[j] = row;
    }
}

void GLAPIENTRY glGetPolygonStipple(GLubyte *mask)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    struct gl_image_ref im;
    if (!mask || !gl_image_setup(&im, mask, 32, 32, GL_COLOR_INDEX, GL_BITMAP, &c->pack))
        return;
    for (int j = 0; j < 32; j++)
        for (int i = 0; i < 32; i++) {
            float v[4] = { (c->poly_stipple_mask[j] & (0x80000000u >> i)) ? 1.0f : 0.0f, 0, 0, 0 };
            gl_image_write(&im, i, j, v);
        }
}

/* ---- the accumulation buffer ------------------------------------------- */

/* Contexts have none (GL allows zero accumulation bits); glAccum then is
   an INVALID_OPERATION, as the spec says. */
void GLAPIENTRY glAccum(GLenum op, GLfloat value)
{
    GET_CONTEXT();
    LIST_SAVE(OP_ACCUM, AE(op), AF(value));
    OUTSIDE_BEGIN();
    (void)value;
    if (op != GL_ACCUM && op != GL_LOAD && op != GL_RETURN && op != GL_MULT && op != GL_ADD) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    gl_error(c, GL_INVALID_OPERATION);
}

void GLAPIENTRY glClearAccum(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    (void)r; (void)g; (void)b; (void)a;
}
