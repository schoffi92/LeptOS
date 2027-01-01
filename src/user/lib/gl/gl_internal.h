/*
 * LeptOS's OpenGL 1.1 (libGL.so.1): what the library's files share.
 *
 * The whole of GL is one state machine, `struct gl_context`, and the
 * pipeline every vertex goes through:
 *
 *   glVertex / glDrawArrays          vertex.c: the current colour, normal and
 *        |                           texture coordinate go with each vertex
 *   modelview, projection            vertex.c: eye and clip coordinates,
 *        |                           texture coordinate generation
 *   primitive assembly               vertex.c: points, lines, polygons
 *        |
 *   clipping                         clip.c: against the view volume, in
 *        |                           clip coordinates (Sutherland-Hodgman)
 *   divide by w, viewport            clip.c: window coordinates
 *        |
 *   rasterization                    raster.c: which pixels, and each one's
 *        |                           depth, colour, texture coordinates
 *   per-fragment operations          fragment.c: texturing (texture.c), fog,
 *        |                           scissor, alpha, stencil, depth tests,
 *        |                           blending, logic op, masks
 *   the colour buffer                context.c: swapped to a window
 *
 * Pixel rectangles (glDrawPixels, glBitmap, glReadPixels, glTexImage2D)
 * go through pixels.c and pixelfmt.c: client memory in any of GL's
 * formats to and from RGBA floats.
 *
 * Conventions: matrices are column-major float[16], as GL gives them
 * (m[col*4 + row]). The colour buffer is RGBA8, 0xAARRGGBB, its rows
 * bottom-up as GL counts them (row 0 is the bottom of the window); the
 * depth buffer is float, 0 near .. 1 far.
 */
#ifndef GL_INTERNAL_H
#define GL_INTERNAL_H

#include <GL/gl.h>
#include <stdint.h>
#include <stddef.h>

#include "GL/lept.h"

/* Extension functions this library exports (glext.h declares only their
   pointer types). */
void GLAPIENTRY glPointParameterfARB(GLenum pname, GLfloat param);
void GLAPIENTRY glPointParameterfvARB(GLenum pname, const GLfloat *params);
void GLAPIENTRY glPointParameterfEXT(GLenum pname, GLfloat param);
void GLAPIENTRY glPointParameterfvEXT(GLenum pname, const GLfloat *params);
void GLAPIENTRY glPointParameterf(GLenum pname, GLfloat param);
void GLAPIENTRY glPointParameterfv(GLenum pname, const GLfloat *params);
void GLAPIENTRY glLockArraysEXT(GLint first, GLsizei count);
void GLAPIENTRY glUnlockArraysEXT(void);

#define GL_MAX_MODELVIEW_DEPTH  32
#define GL_MAX_PROJECTION_DEPTH 4
#define GL_MAX_TEXTURE_DEPTH    4
#define GL_MAX_VIEWPORT         4096
#define GL_MAX_POINT_SIZE       64
#define GL_MAX_LINE_WIDTH       16
#define GL_MAX_OTHER_CAPS       64
#define LGL_MAX_CLIP_PLANES     6       /* glClipPlane */
#define GL_MAX_CLIP_VERTS       16      /* a triangle cut by 6 + 6 planes: at most 15 */
#define LGL_MAX_LIGHTS          8
#define LGL_MAX_TEXTURE_UNITS   4       /* GL_ARB_multitexture */
#define GL_MAX_TEXTURE_LEVELS   12      /* 2048 = 2^11: levels 0..11 */
#define LGL_MAX_TEXTURE_SIZE    2048
#define GL_MAX_PIXEL_MAP        256
#define LGL_MAX_LIST_NESTING    64      /* glCallList inside lists */
#define LGL_MAX_ATTRIB_DEPTH    16      /* glPushAttrib */
#define LGL_MAX_CLIENT_ATTRIB_DEPTH 16  /* glPushClientAttrib */
#define LGL_MAX_NAME_DEPTH      64      /* glPushName */
#define LGL_MAX_EVAL_ORDER      30      /* glMap1, glMap2 */
#define GL_LIST_HASH            256

/* GL 1.2 and EXT names many GL 1.1 programs use anyway: accepted too. */
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_BGR
#define GL_BGR  0x80E0
#define GL_BGRA 0x80E1
#endif

/* What is interpolated across a primitive, per vertex: colour, fog
   distance, and each texture unit's coordinate (A_S..A_Q are unit 0's,
   A_TEX(u) unit u's s). The rasterizer interpolates only the first
   gl_attr_count(c) of them: up to the last unit in use. */
enum { A_R, A_G, A_B, A_A, A_FOG, A_S, A_T, A_P, A_Q,
       A_COUNT = A_S + 4 * LGL_MAX_TEXTURE_UNITS };
#define A_TEX(u) (A_S + 4 * (u))

/* A vertex after the transform. */
struct gl_vertex {
    float eye[4];           /* eye coordinates (fog, lighting) */
    float clip[4];          /* clip coordinates */
    float win[3];           /* window x, y, z (after clipping) */
    float inv_w;            /* 1 / clip w */
    float attr[A_COUNT];    /* front colour, fog, texture coordinates */
    float back[4];          /* back colour (two-sided lighting) */
    uint16_t clipmask;      /* planes it is outside: bits 0-5 the view volume, 6-11 glClipPlane */
    uint8_t edge;           /* glEdgeFlag: the edge from this vertex is a boundary */
};

struct gl_matrix_stack {
    float m[GL_MAX_MODELVIEW_DEPTH][16];
    int depth;              /* m[depth] is the top */
    int max;
};

/* One mipmap level of a texture: RGBA8 texels (0xAARRGGBB), rows bottom
   first as GL gives them. Luminance and intensity are kept in red (and
   copied to green and blue), so sampling never needs to know the format;
   the texture environment does (base_format). */
struct gl_teximage {
    uint32_t *texels;       /* NULL: this level is not defined */
    int width, height;      /* height 1 for a 1D texture */
    GLint internal_format;  /* as the program gave it */
    int border;
};

struct gl_texture {
    GLuint name;
    GLenum target;          /* 0 until first bound; GL_TEXTURE_1D or _2D */
    struct gl_teximage level[GL_MAX_TEXTURE_LEVELS];
    GLenum base_format;     /* of level 0: GL_ALPHA, GL_LUMINANCE, ..., GL_RGBA */
    GLenum min_filter, mag_filter;
    GLenum wrap_s, wrap_t;
    float border_color[4];
    float priority;
    int complete;           /* usable with its filters (texture_check) */
    int generate_mipmap;    /* GL_GENERATE_MIPMAP_SGIS: level 0 makes the rest */
    struct gl_texture *next;    /* hash chain */
};

#define GL_TEX_HASH 256

/* glPixelStore: how client memory is laid out. */
struct gl_pixelstore {
    GLint row_length, skip_rows, skip_pixels, alignment;
    GLboolean swap_bytes, lsb_first;
};

/* A light (glLight). Position and spot direction are kept in eye
   coordinates: transformed by the modelview matrix when they are set. */
struct gl_light {
    GLboolean on;
    float ambient[4], diffuse[4], specular[4];
    float position[4];      /* w = 0: a direction (a light at infinity) */
    float spot_dir[3];
    float spot_exp, spot_cutoff;    /* cutoff 180: not a spotlight */
    float att[3];           /* constant, linear, quadratic attenuation */
};

/* A material (glMaterial): one for front faces, one for back faces. */
struct gl_material {
    float ambient[4], diffuse[4], specular[4], emission[4];
    float shininess;
};

/* An evaluator map (glMap1, glMap2): control points, `k` floats each,
   densely packed (map 2: u-major, point (i, j) at (i * vorder + j) * k). */
struct gl_map1 {
    float u1, u2;
    int order;
    float *pts;
};
struct gl_map2 {
    float u1, u2, v1, v2;
    int uorder, vorder;
    float *pts;
};

/* The extra data a fragment carries from the rasterizer. */
struct gl_frag_info {
    /* each unit's texture coordinate change per pixel (mipmap level) */
    float dsdx[LGL_MAX_TEXTURE_UNITS], dtdx[LGL_MAX_TEXTURE_UNITS];
    float dsdy[LGL_MAX_TEXTURE_UNITS], dtdy[LGL_MAX_TEXTURE_UNITS];
    int polygon;                    /* from a polygon: polygon stipple applies */
};

/* A triangle set up for rasterizing (raster.c), everything its pixels
   need: which rows and columns to look at, its edge functions at the
   first pixel (x0, y0) and how they change, its attributes divided by w,
   and how the texture coordinates change per pixel. Drawing rows ylo..yhi
   of it touches only those rows of the framebuffer, so several threads can
   each draw their own rows of the same triangles (bands.c). */
struct gl_tri {
    int x0, x1, y0, y1;             /* the pixels to look at (inclusive) */
    int64_t ex[3], ey[3];           /* edge i's direction (sub-pixel units) */
    int64_t e_row[3];               /* edge i's value at (x0, y0)'s centre */
    int64_t bias[3];                /* -1: the edge does not own its pixels */
    int na;                         /* attributes in use (gl_attr_count) */
    unsigned textured;              /* bit u: unit u has a texture */
    int polygon;                    /* polygon stipple applies */
    int has_flat;
    float flat[4];                  /* flat shading's colour */
    float pa[3][A_COUNT], iw[3], z[3], inv_area;
    float dSx[LGL_MAX_TEXTURE_UNITS], dSy[LGL_MAX_TEXTURE_UNITS];
    float dTx[LGL_MAX_TEXTURE_UNITS], dTy[LGL_MAX_TEXTURE_UNITS];
    float dQx, dQy;
};

/* Texture coordinate generation (glTexGen), one of s, t, r, q. */
struct gl_texgen {
    GLboolean on;
    GLenum mode;            /* GL_OBJECT_LINEAR, GL_EYE_LINEAR, GL_SPHERE_MAP */
    float object_plane[4], eye_plane[4];
};

/* GL_EXT_texture_env_combine: what a unit with the GL_COMBINE_EXT
   environment does. RGB and alpha each: a function (GL_REPLACE,
   GL_MODULATE, GL_ADD, GL_ADD_SIGNED_EXT, GL_INTERPOLATE_EXT) of up to
   three arguments; argument i is source[i] (GL_TEXTURE, GL_CONSTANT_EXT,
   GL_PRIMARY_COLOR_EXT, GL_PREVIOUS_EXT) taken as operand[i]
   (GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
   GL_ONE_MINUS_SRC_ALPHA); the result times scale (1, 2 or 4), clamped. */
struct gl_combine {
    GLenum func_rgb, func_alpha;
    GLenum source_rgb[3], source_alpha[3];
    GLenum operand_rgb[3], operand_alpha[3];
    float scale_rgb, scale_alpha;
};

/* A texture unit (GL_ARB_multitexture): what glActiveTextureARB chooses.
   Unit 0 is all GL 1.1 knows. */
struct gl_texunit {
    GLboolean tex1d_on, tex2d_on;
    struct gl_texture *bound_1d, *bound_2d;
    GLenum env_mode;        /* glTexEnv */
    float env_color[4];
    struct gl_combine combine;      /* with env_mode GL_COMBINE_EXT */
    struct gl_texgen texgen[4];     /* s, t, r, q */
    struct gl_matrix_stack matrix;  /* its texture matrix stack */
    float cur_tex[4];       /* the current coordinate (glMultiTexCoord) */
    float raster_tex[4];    /* the raster position's */
};

struct lgl_context {
    /* The framebuffer. */
    int width, height;
    uint32_t *color;        /* width * height, bottom-up rows */
    float *depth;           /* NULL: no depth buffer */
    uint8_t *stencil;       /* NULL: no stencil buffer */
    int flags;              /* LGL_DEPTH, LGL_STENCIL */
    int made_current;       /* the first lglMakeCurrent sets the viewport */
    struct gl_post *post;   /* post-processing (post.c), NULL: none */
    void (*post_fn)(uint32_t *, const float *, int, int, void *);  /* lglSetPostCallback */
    void *post_user;
    float post_near, post_far;      /* lglSetPostDepth; far <= near: not given */

    GLenum error;           /* the first error since glGetError */

    /* Triangles of the current drawing command, set up, waiting to be
       drawn by the bands (bands.c): drawn at the next command outside
       glBegin/glEnd, or when the queue is full. */
    struct gl_tri *tris;
    int ntris, cap_tris;
    uint64_t tri_pixels;    /* their bounding boxes' pixels, in all */

    /* glBegin .. glEnd */
    int in_begin;
    GLenum prim;            /* the primitive being built */
    struct gl_vertex *verts;    /* vertices of the current glBegin */
    int nverts, cap_verts;

    /* The current vertex attributes. */
    float cur_color[4];
    float cur_normal[3];
    GLboolean cur_edge;
    float cur_index;        /* glIndex: kept, unused (no colour-index mode) */

    /* Lighting. */
    GLboolean lighting;
    struct gl_light light[LGL_MAX_LIGHTS];
    struct gl_material material[2];     /* front, back */
    float light_model_ambient[4];
    GLboolean local_viewer, two_side;
    GLboolean color_material;   /* the current colour sets a material colour */
    GLenum color_material_face, color_material_mode;

    /* glClipPlane: planes in eye coordinates; inside where p . eye >= 0. */
    float user_plane[LGL_MAX_CLIP_PLANES][4];
    GLboolean user_plane_on[LGL_MAX_CLIP_PLANES];
    unsigned user_planes;   /* the enabled ones, as clipmask bits */

    GLenum draw_buffer, read_buffer;

    /* Transform. */
    GLenum matrix_mode;
    struct gl_matrix_stack modelview, projection;      /* texture: per unit */
    struct gl_matrix_stack *cur_stack;
    float mvp[16];          /* projection * modelview */
    int mvp_dirty;
    float mv_inv[16];       /* the inverse modelview (normals, eye planes) */
    int mv_inv_dirty;
    GLboolean normalize;

    /* Viewport and depth range. */
    int vp_x, vp_y, vp_w, vp_h;
    float near_val, far_val;

    /* Rasterization. */
    GLenum shade_model;     /* GL_SMOOTH, GL_FLAT */
    GLboolean cull;
    GLenum cull_face;       /* GL_BACK, GL_FRONT, GL_FRONT_AND_BACK */
    GLenum front_face;      /* GL_CCW, GL_CW */
    GLenum poly_mode[2];    /* front, back: GL_FILL, GL_LINE, GL_POINT */
    float point_size, line_width;
    /* GL_ARB_point_parameters: a point's size by its distance d from the
       eye: size * sqrt(1 / (a + b d + c d^2)), within min..max. The fade
       threshold is kept for glGet: it needs multisampling, and there is none. */
    float point_min, point_max, point_fade, point_atten[3];
    GLboolean line_stipple;
    GLint stipple_factor;
    GLushort stipple_pattern;
    int stipple_counter;    /* pixels along the current line (strip) */
    GLboolean poly_stipple;
    uint32_t poly_stipple_mask[32];     /* row y: bit x (bit 31 = x 0) */
    GLboolean offset_fill, offset_line, offset_point;
    float offset_factor, offset_units;
    float cur_zoffset;      /* added to the depth of what is drawn now */
    int drawing_polygon;    /* what is drawn now comes from a polygon */

    /* Texturing: the units (glActiveTextureARB chooses which one the
       texture calls change; TU(c) is it), and the texture objects. */
    struct gl_texunit unit[LGL_MAX_TEXTURE_UNITS];
    int active_unit;        /* 0..LGL_MAX_TEXTURE_UNITS-1 */
    int client_unit;        /* glClientActiveTextureARB: whose coordinate array */
    unsigned combine_units; /* bit u: unit u's environment is GL_COMBINE_EXT */
    struct gl_texture default_1d, default_2d;   /* texture object 0 */
    struct gl_texture *tex_hash[GL_TEX_HASH];
    GLuint next_tex_name;   /* where glGenTextures looks for a free name */

    /* Fog. */
    GLboolean fog;
    GLenum fog_mode;
    float fog_color[4], fog_density, fog_start, fog_end;

    /* Per-fragment operations. */
    GLboolean scissor_test;
    int sc_x, sc_y, sc_w, sc_h;
    GLboolean alpha_test;
    GLenum alpha_func;
    float alpha_ref;
    GLboolean stencil_test;
    GLenum stencil_func;
    GLint stencil_ref;
    GLuint stencil_value_mask, stencil_write_mask;
    GLenum stencil_fail, stencil_zfail, stencil_zpass;
    GLboolean depth_test;
    GLenum depth_func;
    GLboolean depth_mask;
    GLboolean blend;
    GLenum blend_src, blend_dst;
    GLboolean logic_op;
    GLenum logic_op_mode;
    GLboolean color_mask[4];
    uint32_t color_write_mask;  /* color_mask as bits of a pixel */

    /* glClear */
    float clear_color[4];
    float clear_depth;
    int clear_stencil;

    /* Pixel rectangles. */
    struct gl_pixelstore pack, unpack;
    float red_scale, red_bias, green_scale, green_bias, blue_scale, blue_bias;
    float alpha_scale, alpha_bias, depth_scale, depth_bias;
    GLint index_shift, index_offset;
    GLboolean map_color, map_stencil;
    /* glPixelMap R_TO_R, G_TO_G, B_TO_B, A_TO_A (used with GL_MAP_COLOR). */
    float pixel_map[4][GL_MAX_PIXEL_MAP];
    int pixel_map_size[4];
    float zoom_x, zoom_y;
    /* The raster position (glRasterPos): window coordinates, and what a
       fragment there has. */
    float raster_pos[4];    /* x, y, z, clip w */
    float raster_color[4], raster_distance;     /* the coordinates: per unit */
    GLboolean raster_valid;

    /* glDrawArrays, glDrawElements */
    struct gl_array {
        GLboolean enabled;
        GLint size;
        GLenum type;
        GLsizei stride;
        const void *ptr;
    } va_vertex, va_color, va_normal, va_edge;
    struct gl_array va_tex[LGL_MAX_TEXTURE_UNITS];      /* per unit */

    /* Capabilities glEnable accepts that nothing uses yet. */
    struct { GLenum cap; GLboolean on; } other_caps[GL_MAX_OTHER_CAPS];
    int n_other_caps;

    GLenum hint[5];         /* perspective, point, line, polygon smooth, fog */
    GLboolean dither;

    /* Display lists (list.c). */
    struct gl_list *list_hash[GL_LIST_HASH];
    struct gl_list *compiling;      /* the list glNewList opened, or NULL */
    GLenum list_mode;               /* 0, GL_COMPILE, GL_COMPILE_AND_EXECUTE */
    GLuint list_base;
    int list_depth;                 /* glCallList nesting while executing */

    /* glPushAttrib, glPushClientAttrib (attrib.c). */
    struct gl_attrib *attrib_stack[LGL_MAX_ATTRIB_DEPTH];
    int attrib_depth;
    struct gl_client_attrib {
        GLbitfield mask;
        struct gl_pixelstore pack, unpack;
        struct gl_array va_vertex, va_color, va_normal, va_edge;
        struct gl_array va_tex[LGL_MAX_TEXTURE_UNITS];
        int client_unit;
    } client_attrib[LGL_MAX_CLIENT_ATTRIB_DEPTH];
    int client_attrib_depth;

    /* Selection and feedback (select.c). */
    GLenum render_mode;             /* GL_RENDER, GL_SELECT, GL_FEEDBACK */
    GLuint *select_buf;
    GLsizei select_size;
    GLsizei select_count;           /* words written */
    GLint select_hits;
    int select_overflow;
    GLboolean hit_flag;             /* something drew since the last record */
    float hit_min, hit_max;
    GLuint name_stack[LGL_MAX_NAME_DEPTH];
    int name_depth;
    GLfloat *fb_buf;
    GLsizei fb_size;
    GLenum fb_type;
    GLsizei fb_count;
    int fb_overflow;

    /* Evaluators (eval.c): MAP1/MAP2 _COLOR_4, _INDEX, _NORMAL,
       _TEXTURE_COORD_1..4, _VERTEX_3, _VERTEX_4, in enum order. */
    struct gl_map1 map1[9];
    struct gl_map2 map2[9];
    GLboolean map1_on[9], map2_on[9];
    GLboolean auto_normal;
    int grid1_n;
    float grid1_u1, grid1_u2;
    int grid2_un, grid2_vn;
    float grid2_u1, grid2_u2, grid2_v1, grid2_v2;
};

typedef struct lgl_context gl_context;

/* The active texture unit: the one glTexEnv, glTexGen, glBindTexture,
   glEnable(GL_TEXTURE_2D), the texture matrix and glTexCoord change. */
#define TU(c) (&(c)->unit[(c)->active_unit])

/* The calling thread's current context (context.c); NULL: none. */
extern __thread gl_context *gl_current;

/* Record an error: only the first one sticks until glGetError. */
void gl_error(gl_context *c, GLenum e);

/* Every GL entry point starts with one of these. GET_CONTEXT: no context,
   nothing to do (GL calls without a context are undefined; we ignore
   them). OUTSIDE_BEGIN: the command is not allowed between glBegin and
   glEnd. */
#define GET_CONTEXT(ret) \
    gl_context *c = gl_current; \
    if (!c) return ret; \
    if (c->ntris && !c->in_begin) gl_bands_flush(c)
/* GET_CONTEXT draws the triangles waiting for the bands first (bands.c),
   so they see the state they were made with and anything reading the
   framebuffer sees them. GET_VERTEX_CONTEXT does not: for the commands
   that only shape vertices (vertex.c, matrix.c, light.c, glMultiTexCoord),
   which waiting triangles, already lit and transformed, no longer need. */
#define GET_VERTEX_CONTEXT(ret) \
    gl_context *c = gl_current; \
    if (!c) return ret
#define OUTSIDE_BEGIN(ret) \
    if (c->in_begin) { gl_error(c, GL_INVALID_OPERATION); return ret; }

/* ---- display lists (list.c) --------------------------------------------

   Between glNewList and glEndList each command that can go in a list is
   recorded: right after GET_CONTEXT, before it checks anything (errors
   come when the list runs), it calls LIST_SAVE with its opcode and
   arguments. Under GL_COMPILE the command then returns; under
   GL_COMPILE_AND_EXECUTE it goes on and runs too. The commands that
   never go in a list (glGen/DeleteLists, glGet, glReadPixels, glPixelStore,
   the client arrays, ...) simply have no LIST_SAVE. Where a family of
   entry points funnels into one function (glColor3ub .. glColor4dv into
   color4), the funnel records, once, in its canonical float form. */
union gl_arg {
    GLfloat f;
    GLint i;
    GLuint u;
    GLenum e;
    GLdouble d;
    void *p;
};

enum gl_op {
    OP_BEGIN = 1, OP_END, OP_VERTEX, OP_COLOR, OP_NORMAL, OP_TEXCOORD, OP_INDEX,
    OP_EDGE_FLAG, OP_RASTER_POS,
    OP_MATRIX_MODE, OP_LOAD_IDENTITY, OP_LOAD_MATRIX, OP_MULT_MATRIX,
    OP_PUSH_MATRIX, OP_POP_MATRIX, OP_TRANSLATE, OP_SCALE, OP_ROTATE,
    OP_FRUSTUM, OP_ORTHO,
    OP_VIEWPORT, OP_DEPTH_RANGE, OP_SHADE_MODEL, OP_CULL_FACE, OP_FRONT_FACE,
    OP_POLYGON_MODE, OP_POINT_SIZE, OP_LINE_WIDTH, OP_DEPTH_FUNC, OP_DEPTH_MASK,
    OP_COLOR_MASK, OP_CLEAR_COLOR, OP_CLEAR_DEPTH, OP_CLEAR_STENCIL, OP_CLEAR,
    OP_DRAW_BUFFER, OP_READ_BUFFER,
    OP_SCISSOR, OP_ALPHA_FUNC, OP_STENCIL_FUNC, OP_STENCIL_OP, OP_STENCIL_MASK,
    OP_BLEND_FUNC, OP_LOGIC_OP, OP_FOG, OP_POLYGON_OFFSET, OP_LINE_STIPPLE,
    OP_ENABLE, OP_DISABLE, OP_HINT,
    OP_MATERIAL, OP_COLOR_MATERIAL, OP_LIGHT, OP_LIGHT_MODEL, OP_CLIP_PLANE,
    OP_PIXEL_TRANSFER, OP_PIXEL_ZOOM, OP_PIXEL_MAPFV, OP_PIXEL_MAPUIV, OP_PIXEL_MAPUSV,
    OP_DRAW_PIXELS, OP_COPY_PIXELS, OP_BITMAP, OP_POLYGON_STIPPLE, OP_ACCUM,
    OP_BIND_TEXTURE, OP_PRIORITIZE_TEXTURES, OP_TEX_IMAGE_1D, OP_TEX_IMAGE_2D,
    OP_TEX_SUB_IMAGE_1D, OP_TEX_SUB_IMAGE_2D, OP_COPY_TEX_IMAGE_1D,
    OP_COPY_TEX_IMAGE_2D, OP_COPY_TEX_SUB_IMAGE_1D, OP_COPY_TEX_SUB_IMAGE_2D,
    OP_TEX_PARAMETER, OP_TEX_ENV, OP_TEX_GEN,
    OP_CALL_LIST, OP_CALL_LISTS, OP_LIST_BASE,
    OP_PUSH_ATTRIB, OP_POP_ATTRIB,
    OP_INIT_NAMES, OP_LOAD_NAME, OP_PUSH_NAME, OP_POP_NAME, OP_PASS_THROUGH,
    OP_MAP1, OP_MAP2, OP_MAP_GRID1, OP_MAP_GRID2, OP_EVAL_COORD1, OP_EVAL_COORD2,
    OP_EVAL_MESH1, OP_EVAL_MESH2, OP_EVAL_POINT1, OP_EVAL_POINT2,
    OP_ACTIVE_TEXTURE, OP_MULTI_TEXCOORD, OP_POINT_PARAMETER,
};

/* Record a command with n arguments. 1: compile only (the caller returns);
   0: the caller runs it too. */
int gl_list_save(gl_context *c, int op, int n, const union gl_arg *a);
/* The same with a copy of `bytes` bytes of client memory (NULL: none) as
   one more argument. */
int gl_list_save_blob(gl_context *c, int op, int n, const union gl_arg *a,
                      const void *data, size_t bytes);
/* The same for an image in client memory: its bytes as glPixelStore's
   unpack state lays them out, and that state, so it unpacks the same way
   when the list runs. */
int gl_list_save_image(gl_context *c, int op, int n, const union gl_arg *a,
                       const void *data, int width, int height, GLenum format, GLenum type);
void gl_list_free_all(gl_context *c);
/* The name of the list being compiled (GL_LIST_INDEX), 0 if none. */
GLuint gl_list_index(gl_context *c);

#define AF(x) { .f = (GLfloat)(x) }
#define AI(x) { .i = (GLint)(x) }
#define AU(x) { .u = (GLuint)(x) }
#define AE(x) { .e = (GLenum)(x) }
#define AD(x) { .d = (GLdouble)(x) }

#define LIST_SAVE(op, ...) do { \
        if (c->list_mode) { \
            const union gl_arg a_[] = { __VA_ARGS__ }; \
            if (gl_list_save(c, op, (int)(sizeof a_ / sizeof a_[0]), a_)) return; \
        } \
    } while (0)
#define LIST_SAVE0(op) do { \
        if (c->list_mode && gl_list_save(c, op, 0, NULL)) return; \
    } while (0)

/* attrib.c */
void gl_attrib_free_all(gl_context *c);

/* select.c: in GL_SELECT and GL_FEEDBACK modes primitives come here
   instead of the rasterizer (window coordinates; `flat` as there). */
void gl_select_init(gl_context *c);
/* A hit at window depth z (selection mode). */
void gl_select_hit(gl_context *c, float z);
void gl_feedback_point(gl_context *c, const struct gl_vertex *v);
void gl_feedback_line(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                      const float *flat);
void gl_feedback_polygon(gl_context *c, const struct gl_vertex *v, int n, const float *flat);
/* glBitmap, glDrawPixels, glCopyPixels outside GL_RENDER: the token and
   the raster position. 1: handled (draw nothing). */
int gl_feedback_raster(gl_context *c, GLenum token);

/* eval.c */
void gl_eval_init(gl_context *c);
void gl_eval_free(gl_context *c);
/* The enable flag of a GL_MAP1_* / GL_MAP2_* capability, or NULL. */
GLboolean *gl_eval_cap(gl_context *c, GLenum cap);

/* matrix.c */
void gl_matrix_init(gl_context *c);
void gl_mat_mul(float *out, const float *a, const float *b);   /* out = a * b */
void gl_mat_transform(float out[4], const float *m, const float in[4]);
int gl_mat_invert(float *out, const float *m);                 /* 0: singular */
void gl_update_mvp(gl_context *c);
const float *gl_modelview_inverse(gl_context *c);

/* vertex.c */
void gl_emit_vertex(gl_context *c, const float pos[4]);
void gl_draw_vertices(gl_context *c, GLenum mode, struct gl_vertex *v, int n);
/* Transform pos with the current attributes into v (also glRasterPos). */
void gl_transform_vertex(gl_context *c, const float pos[4], struct gl_vertex *v);

/* light.c */
void gl_light_init(gl_context *c);
/* The current normal in eye coordinates (normalized with GL_NORMALIZE). */
void gl_eye_normal(gl_context *c, float out[3]);
/* Light vertex v (eye coordinates set): its front and back colours. */
void gl_light_vertex(gl_context *c, struct gl_vertex *v);
/* GL_COLOR_MATERIAL: copy the current colour into the material. */
void gl_color_material_update(gl_context *c);

/* clip.c: one primitive, its vertices transformed (clip and eye
   coordinates set). Polygons arrive as triangles (vertex.c splits quads
   and polygons into a fan); `edges` says which of a triangle's edges are
   boundaries of the polygon (bit i: the edge from vertex i to i+1), the
   ones GL_LINE mode draws (glEdgeFlag). `provoking`: the vertex whose
   colour a flat-shaded primitive takes. */
void gl_clip_point(gl_context *c, const struct gl_vertex *v);
void gl_clip_line(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                  const struct gl_vertex *provoking);
void gl_clip_triangle(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                      const struct gl_vertex *d, const struct gl_vertex *provoking,
                      unsigned edges);
void gl_viewport_transform(gl_context *c, struct gl_vertex *v);

/* raster.c: primitives in window coordinates. `flat`: a colour for every
   fragment (flat shading), or NULL. A back face arrives with its back
   colours already in attr (clip.c). */
void gl_raster_point(gl_context *c, const struct gl_vertex *v);
void gl_raster_line(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                    const float *flat);
void gl_raster_triangle(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                        const struct gl_vertex *d, const float *flat);
/* Rows ylo..yhi of a set-up triangle (only those it covers). fi: the
   caller's own (each thread has one). */
void gl_raster_rows(gl_context *c, const struct gl_tri *t, int ylo, int yhi,
                    struct gl_frag_info *fi);

/* bands.c: drawing on several threads (docs/opengl.md, "Threads").
   gl_bands_add: a set-up triangle, drawn at once on one thread, or queued
   for the bands. gl_bands_flush: every queued triangle drawn, all threads
   done, before the call returns. */
void gl_bands_add(gl_context *c, const struct gl_tri *t);
void gl_bands_flush(gl_context *c);
void gl_bands_free(gl_context *c);

/* fragment.c: one fragment through the per-fragment operations into the
   framebuffer. x, y are inside the buffer; attr holds A_COUNT values
   (changed on the way: texturing and fog work on them). */
void gl_fragment(gl_context *c, int x, int y, float z, float *attr,
                 const struct gl_frag_info *fi);
void gl_update_color_mask(gl_context *c);
int gl_scissor_box(gl_context *c, int *x0, int *y0, int *x1, int *y1);

/* texture.c */
void gl_texture_init(gl_context *c);
void gl_texture_free(gl_context *c);

/* post.c: the post-processing chain (lglSetPost) and the copy through it. */
void gl_post_free(gl_context *c);
void gl_post_copy(gl_context *c, uint32_t *dst, int stride, int w, int h);
/* The texture object `name` of target (0: the default one); NULL if there
   is none by that name. */
struct gl_texture *gl_texture_lookup(gl_context *c, GLenum target, GLuint name);
/* After glPopAttrib changed t's parameters. */
void gl_texture_params_changed(struct gl_texture *t);
/* The texture unit u textures with now, or NULL (off, or not complete). */
struct gl_texture *gl_unit_texture(gl_context *c, int u);
/* How many units count: one past the last unit with a texture (at least
   1: unit 0's coordinate is always worked out, for feedback). */
int gl_units_used(gl_context *c);
/* Work out combine_units again (after glPopAttrib). */
void gl_update_combine(gl_context *c);
/* The vertex attributes worth interpolating: A_TEX(gl_units_used(c)). */
int gl_attr_count(gl_context *c);
/* Apply unit u's texture t to the fragment colour in attr (its
   environment), from its coordinate A_TEX(u). primary: the fragment's
   colour before any unit (GL_PRIMARY_COLOR_EXT). */
void gl_texture_fragment(gl_context *c, int u, struct gl_texture *t, float *attr,
                         const float primary[4], const struct gl_frag_info *fi);
/* Unit u's texture coordinate generation for a vertex (glTexGen). */
void gl_texgen(gl_context *c, int u, const float obj[4], const float eye[4],
               const float eye_normal[3], float tex[4]);

/* pixelfmt.c: rectangles of pixels in client memory. */
int gl_format_components(GLenum format);    /* 0: not a pixel format */
int gl_type_valid(GLenum type);
/* Read pixel i of row `row` of an image in client memory as RGBA (or
   rgba[0] = the depth, stencil or index value for those formats). */
struct gl_image_ref {
    const uint8_t *base;
    int width, height;
    GLenum format, type;
    const struct gl_pixelstore *store;
    size_t row_bytes;       /* computed by gl_image_setup */
    int comps;
    int elem_size;
};
int gl_image_setup(struct gl_image_ref *im, const void *data, int width, int height,
                   GLenum format, GLenum type, const struct gl_pixelstore *store);
void gl_image_read(const struct gl_image_ref *im, int x, int row, float out[4]);
void gl_image_write(const struct gl_image_ref *im, int x, int row, const float in[4]);
/* Scale and bias (glPixelTransfer) on an RGBA colour, clamped. */
void gl_pixel_transfer(gl_context *c, float rgba[4]);

/* Clamping helpers. */
static inline float gl_clampf(float v)
{
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

static inline uint32_t gl_pack_color(const float *rgba)
{
    uint32_t r = (uint32_t)(gl_clampf(rgba[0]) * 255.0f + 0.5f);
    uint32_t g = (uint32_t)(gl_clampf(rgba[1]) * 255.0f + 0.5f);
    uint32_t b = (uint32_t)(gl_clampf(rgba[2]) * 255.0f + 0.5f);
    uint32_t a = (uint32_t)(gl_clampf(rgba[3]) * 255.0f + 0.5f);
    return a << 24 | r << 16 | g << 8 | b;
}

static inline void gl_unpack_color(uint32_t p, float *rgba)
{
    rgba[0] = (float)((p >> 16) & 0xFF) * (1.0f / 255.0f);
    rgba[1] = (float)((p >> 8) & 0xFF) * (1.0f / 255.0f);
    rgba[2] = (float)(p & 0xFF) * (1.0f / 255.0f);
    rgba[3] = (float)(p >> 24) * (1.0f / 255.0f);
}

#endif
