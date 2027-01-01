/*
 * glGetBooleanv, glGetIntegerv, glGetFloatv, glGetDoublev.
 *
 * One function (values()) knows every queryable value, as doubles; the
 * four entry points convert. GL's conversion rules: to boolean, nonzero is
 * GL_TRUE; to integer, floats are rounded, except colours and normals,
 * which map [-1, 1] linearly onto the whole integer range.
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

enum { PLAIN, COLOR };

/* The value(s) of pname into out; their count, 0 if pname is unknown. */
static int values(gl_context *c, GLenum pname, double *out, int *kind)
{
    *kind = PLAIN;
    const float *m;
    switch (pname) {
    /* Current vertex attributes. */
    case GL_CURRENT_COLOR:
        *kind = COLOR;
        for (int i = 0; i < 4; i++) out[i] = c->cur_color[i];
        return 4;
    case GL_CURRENT_NORMAL:
        *kind = COLOR;
        for (int i = 0; i < 3; i++) out[i] = c->cur_normal[i];
        return 3;
    case GL_CURRENT_TEXTURE_COORDS:
        for (int i = 0; i < 4; i++) out[i] = TU(c)->cur_tex[i];     /* the active unit's */
        return 4;
    case GL_EDGE_FLAG: out[0] = c->cur_edge; return 1;

    /* Transform. */
    case GL_MATRIX_MODE: out[0] = c->matrix_mode; return 1;
    case GL_MODELVIEW_MATRIX:  m = c->modelview.m[c->modelview.depth]; goto matrix;
    case GL_PROJECTION_MATRIX: m = c->projection.m[c->projection.depth]; goto matrix;
    case GL_TEXTURE_MATRIX:    m = TU(c)->matrix.m[TU(c)->matrix.depth]; goto matrix;
    matrix:
        for (int i = 0; i < 16; i++) out[i] = m[i];
        return 16;
    case GL_MODELVIEW_STACK_DEPTH:  out[0] = c->modelview.depth + 1; return 1;
    case GL_PROJECTION_STACK_DEPTH: out[0] = c->projection.depth + 1; return 1;
    case GL_TEXTURE_STACK_DEPTH:    out[0] = TU(c)->matrix.depth + 1; return 1;
    case GL_NORMALIZE: out[0] = c->normalize; return 1;
    case GL_VIEWPORT:
        out[0] = c->vp_x; out[1] = c->vp_y; out[2] = c->vp_w; out[3] = c->vp_h;
        return 4;
    case GL_DEPTH_RANGE: out[0] = c->near_val; out[1] = c->far_val; return 2;

    /* Rasterization. */
    case GL_SHADE_MODEL: out[0] = c->shade_model; return 1;
    case GL_CULL_FACE: out[0] = c->cull; return 1;
    case GL_CULL_FACE_MODE: out[0] = c->cull_face; return 1;
    case GL_FRONT_FACE: out[0] = c->front_face; return 1;
    case GL_POLYGON_MODE: out[0] = c->poly_mode[0]; out[1] = c->poly_mode[1]; return 2;
    case GL_POINT_SIZE: out[0] = c->point_size; return 1;
    case GL_POINT_SIZE_MIN_ARB: out[0] = c->point_min; return 1;
    case GL_POINT_SIZE_MAX_ARB: out[0] = c->point_max; return 1;
    case GL_POINT_FADE_THRESHOLD_SIZE_ARB: out[0] = c->point_fade; return 1;
    case GL_POINT_DISTANCE_ATTENUATION_ARB:
        for (int i = 0; i < 3; i++) out[i] = c->point_atten[i];
        return 3;
    case GL_LINE_WIDTH: out[0] = c->line_width; return 1;
    case GL_POINT_SIZE_RANGE: out[0] = 1; out[1] = GL_MAX_POINT_SIZE; return 2;
    case GL_POINT_SIZE_GRANULARITY: out[0] = 1; return 1;
    case GL_LINE_WIDTH_RANGE: out[0] = 1; out[1] = GL_MAX_LINE_WIDTH; return 2;
    case GL_LINE_WIDTH_GRANULARITY: out[0] = 1; return 1;

    /* Framebuffer operations. */
    case GL_DEPTH_TEST: out[0] = c->depth_test; return 1;
    case GL_DEPTH_FUNC: out[0] = c->depth_func; return 1;
    case GL_DEPTH_WRITEMASK: out[0] = c->depth_mask; return 1;
    case GL_COLOR_WRITEMASK:
        for (int i = 0; i < 4; i++) out[i] = c->color_mask[i];
        return 4;
    case GL_COLOR_CLEAR_VALUE:
        *kind = COLOR;
        for (int i = 0; i < 4; i++) out[i] = c->clear_color[i];
        return 4;
    case GL_DEPTH_CLEAR_VALUE: out[0] = c->clear_depth; return 1;
    case GL_STENCIL_CLEAR_VALUE: out[0] = c->clear_stencil; return 1;
    case GL_DITHER: out[0] = c->dither; return 1;
    case GL_RGBA_MODE: out[0] = 1; return 1;
    case GL_INDEX_MODE: out[0] = 0; return 1;
    case GL_DOUBLEBUFFER: out[0] = 1; return 1;
    case GL_STEREO: out[0] = 0; return 1;
    case GL_DRAW_BUFFER: out[0] = c->draw_buffer; return 1;
    case GL_READ_BUFFER: out[0] = c->read_buffer; return 1;

    /* Lighting and clip planes. */
    case GL_LIGHTING: out[0] = c->lighting; return 1;
    case GL_LIGHT0: case GL_LIGHT1: case GL_LIGHT2: case GL_LIGHT3:
    case GL_LIGHT4: case GL_LIGHT5: case GL_LIGHT6: case GL_LIGHT7:
        out[0] = c->light[pname - GL_LIGHT0].on; return 1;
    case GL_LIGHT_MODEL_AMBIENT:
        *kind = COLOR;
        for (int i = 0; i < 4; i++) out[i] = c->light_model_ambient[i];
        return 4;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: out[0] = c->local_viewer; return 1;
    case GL_LIGHT_MODEL_TWO_SIDE: out[0] = c->two_side; return 1;
    case GL_COLOR_MATERIAL: out[0] = c->color_material; return 1;
    case GL_COLOR_MATERIAL_FACE: out[0] = c->color_material_face; return 1;
    case GL_COLOR_MATERIAL_PARAMETER: out[0] = c->color_material_mode; return 1;
    case GL_MAX_LIGHTS: out[0] = LGL_MAX_LIGHTS; return 1;
    case GL_CLIP_PLANE0: case GL_CLIP_PLANE1: case GL_CLIP_PLANE2:
    case GL_CLIP_PLANE3: case GL_CLIP_PLANE4: case GL_CLIP_PLANE5:
        out[0] = c->user_plane_on[pname - GL_CLIP_PLANE0]; return 1;
    case GL_MAX_CLIP_PLANES: out[0] = LGL_MAX_CLIP_PLANES; return 1;
    case GL_CURRENT_INDEX: out[0] = c->cur_index; return 1;

    case GL_SCISSOR_TEST: out[0] = c->scissor_test; return 1;
    case GL_SCISSOR_BOX:
        out[0] = c->sc_x; out[1] = c->sc_y; out[2] = c->sc_w; out[3] = c->sc_h;
        return 4;
    case GL_ALPHA_TEST: out[0] = c->alpha_test; return 1;
    case GL_ALPHA_TEST_FUNC: out[0] = c->alpha_func; return 1;
    case GL_ALPHA_TEST_REF: *kind = COLOR; out[0] = c->alpha_ref; return 1;
    /* Masks as their bit pattern: all ones reads back as -1. */
    case GL_STENCIL_TEST: out[0] = c->stencil_test; return 1;
    case GL_STENCIL_FUNC: out[0] = c->stencil_func; return 1;
    case GL_STENCIL_REF: out[0] = c->stencil_ref; return 1;
    case GL_STENCIL_VALUE_MASK: out[0] = (int32_t)c->stencil_value_mask; return 1;
    case GL_STENCIL_WRITEMASK: out[0] = (int32_t)c->stencil_write_mask; return 1;
    case GL_STENCIL_FAIL: out[0] = c->stencil_fail; return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL: out[0] = c->stencil_zfail; return 1;
    case GL_STENCIL_PASS_DEPTH_PASS: out[0] = c->stencil_zpass; return 1;
    case GL_BLEND: out[0] = c->blend; return 1;
    case GL_BLEND_SRC: out[0] = c->blend_src; return 1;
    case GL_BLEND_DST: out[0] = c->blend_dst; return 1;
    case GL_COLOR_LOGIC_OP: out[0] = c->logic_op; return 1;
    case GL_LOGIC_OP_MODE: out[0] = c->logic_op_mode; return 1;
    case GL_INDEX_LOGIC_OP: out[0] = 0; return 1;
    case GL_INDEX_CLEAR_VALUE: case GL_INDEX_WRITEMASK: out[0] = 0; return 1;
    case GL_ACCUM_CLEAR_VALUE: *kind = COLOR; out[0] = out[1] = out[2] = out[3] = 0; return 4;

    /* Fog. */
    case GL_FOG: out[0] = c->fog; return 1;
    case GL_FOG_MODE: out[0] = c->fog_mode; return 1;
    case GL_FOG_DENSITY: out[0] = c->fog_density; return 1;
    case GL_FOG_START: out[0] = c->fog_start; return 1;
    case GL_FOG_END: out[0] = c->fog_end; return 1;
    case GL_FOG_INDEX: out[0] = 0; return 1;
    case GL_FOG_COLOR:
        *kind = COLOR;
        for (int i = 0; i < 4; i++) out[i] = c->fog_color[i];
        return 4;

    /* Stipples and polygon offset. */
    case GL_LINE_STIPPLE: out[0] = c->line_stipple; return 1;
    case GL_LINE_STIPPLE_PATTERN: out[0] = c->stipple_pattern; return 1;
    case GL_LINE_STIPPLE_REPEAT: out[0] = c->stipple_factor; return 1;
    case GL_POLYGON_STIPPLE: out[0] = c->poly_stipple; return 1;
    case GL_POLYGON_OFFSET_FILL: out[0] = c->offset_fill; return 1;
    case GL_POLYGON_OFFSET_LINE: out[0] = c->offset_line; return 1;
    case GL_POLYGON_OFFSET_POINT: out[0] = c->offset_point; return 1;
    case GL_POLYGON_OFFSET_FACTOR: out[0] = c->offset_factor; return 1;
    case GL_POLYGON_OFFSET_UNITS: out[0] = c->offset_units; return 1;

    /* Texturing. */
    case GL_TEXTURE_1D: out[0] = TU(c)->tex1d_on; return 1;
    case GL_TEXTURE_2D: out[0] = TU(c)->tex2d_on; return 1;
    case GL_TEXTURE_BINDING_1D: out[0] = TU(c)->bound_1d->name; return 1;
    case GL_TEXTURE_BINDING_2D: out[0] = TU(c)->bound_2d->name; return 1;
    case GL_TEXTURE_GEN_S: out[0] = TU(c)->texgen[0].on; return 1;
    case GL_TEXTURE_GEN_T: out[0] = TU(c)->texgen[1].on; return 1;
    case GL_TEXTURE_GEN_R: out[0] = TU(c)->texgen[2].on; return 1;
    case GL_TEXTURE_GEN_Q: out[0] = TU(c)->texgen[3].on; return 1;
    case GL_MAX_TEXTURE_UNITS_ARB: out[0] = LGL_MAX_TEXTURE_UNITS; return 1;
    case GL_ACTIVE_TEXTURE_ARB: out[0] = GL_TEXTURE0_ARB + c->active_unit; return 1;
    case GL_CLIENT_ACTIVE_TEXTURE_ARB: out[0] = GL_TEXTURE0_ARB + c->client_unit; return 1;
    case GL_MAX_TEXTURE_SIZE: out[0] = LGL_MAX_TEXTURE_SIZE; return 1;

    /* Pixels. */
    case GL_UNPACK_SWAP_BYTES: out[0] = c->unpack.swap_bytes; return 1;
    case GL_UNPACK_LSB_FIRST: out[0] = c->unpack.lsb_first; return 1;
    case GL_UNPACK_ROW_LENGTH: out[0] = c->unpack.row_length; return 1;
    case GL_UNPACK_SKIP_ROWS: out[0] = c->unpack.skip_rows; return 1;
    case GL_UNPACK_SKIP_PIXELS: out[0] = c->unpack.skip_pixels; return 1;
    case GL_UNPACK_ALIGNMENT: out[0] = c->unpack.alignment; return 1;
    case GL_PACK_SWAP_BYTES: out[0] = c->pack.swap_bytes; return 1;
    case GL_PACK_LSB_FIRST: out[0] = c->pack.lsb_first; return 1;
    case GL_PACK_ROW_LENGTH: out[0] = c->pack.row_length; return 1;
    case GL_PACK_SKIP_ROWS: out[0] = c->pack.skip_rows; return 1;
    case GL_PACK_SKIP_PIXELS: out[0] = c->pack.skip_pixels; return 1;
    case GL_PACK_ALIGNMENT: out[0] = c->pack.alignment; return 1;
    case GL_MAP_COLOR: out[0] = c->map_color; return 1;
    case GL_MAP_STENCIL: out[0] = c->map_stencil; return 1;
    case GL_INDEX_SHIFT: out[0] = c->index_shift; return 1;
    case GL_INDEX_OFFSET: out[0] = c->index_offset; return 1;
    case GL_RED_SCALE: out[0] = c->red_scale; return 1;
    case GL_RED_BIAS: out[0] = c->red_bias; return 1;
    case GL_GREEN_SCALE: out[0] = c->green_scale; return 1;
    case GL_GREEN_BIAS: out[0] = c->green_bias; return 1;
    case GL_BLUE_SCALE: out[0] = c->blue_scale; return 1;
    case GL_BLUE_BIAS: out[0] = c->blue_bias; return 1;
    case GL_ALPHA_SCALE: out[0] = c->alpha_scale; return 1;
    case GL_ALPHA_BIAS: out[0] = c->alpha_bias; return 1;
    case GL_DEPTH_SCALE: out[0] = c->depth_scale; return 1;
    case GL_DEPTH_BIAS: out[0] = c->depth_bias; return 1;
    case GL_ZOOM_X: out[0] = c->zoom_x; return 1;
    case GL_ZOOM_Y: out[0] = c->zoom_y; return 1;
    case GL_PIXEL_MAP_R_TO_R_SIZE: out[0] = c->pixel_map_size[0]; return 1;
    case GL_PIXEL_MAP_G_TO_G_SIZE: out[0] = c->pixel_map_size[1]; return 1;
    case GL_PIXEL_MAP_B_TO_B_SIZE: out[0] = c->pixel_map_size[2]; return 1;
    case GL_PIXEL_MAP_A_TO_A_SIZE: out[0] = c->pixel_map_size[3]; return 1;
    case GL_PIXEL_MAP_I_TO_I_SIZE: case GL_PIXEL_MAP_S_TO_S_SIZE:
    case GL_PIXEL_MAP_I_TO_R_SIZE: case GL_PIXEL_MAP_I_TO_G_SIZE:
    case GL_PIXEL_MAP_I_TO_B_SIZE: case GL_PIXEL_MAP_I_TO_A_SIZE:
        out[0] = 1; return 1;
    case GL_MAX_PIXEL_MAP_TABLE: out[0] = GL_MAX_PIXEL_MAP; return 1;
    case GL_CURRENT_RASTER_POSITION:
        for (int i = 0; i < 4; i++) out[i] = c->raster_pos[i];
        return 4;
    case GL_CURRENT_RASTER_COLOR:
        *kind = COLOR;
        for (int i = 0; i < 4; i++) out[i] = c->raster_color[i];
        return 4;
    case GL_CURRENT_RASTER_TEXTURE_COORDS:
        for (int i = 0; i < 4; i++) out[i] = TU(c)->raster_tex[i];
        return 4;
    case GL_CURRENT_RASTER_DISTANCE: out[0] = c->raster_distance; return 1;
    case GL_CURRENT_RASTER_POSITION_VALID: out[0] = c->raster_valid; return 1;

    /* Hints. */
    case GL_PERSPECTIVE_CORRECTION_HINT: out[0] = c->hint[0]; return 1;
    case GL_POINT_SMOOTH_HINT:   out[0] = c->hint[1]; return 1;
    case GL_LINE_SMOOTH_HINT:    out[0] = c->hint[2]; return 1;
    case GL_POLYGON_SMOOTH_HINT: out[0] = c->hint[3]; return 1;
    case GL_FOG_HINT:            out[0] = c->hint[4]; return 1;

    /* Vertex arrays. */
    case GL_VERTEX_ARRAY: out[0] = c->va_vertex.enabled; return 1;
    case GL_VERTEX_ARRAY_SIZE: out[0] = c->va_vertex.size; return 1;
    case GL_VERTEX_ARRAY_TYPE: out[0] = c->va_vertex.type; return 1;
    case GL_VERTEX_ARRAY_STRIDE: out[0] = c->va_vertex.stride; return 1;
    case GL_COLOR_ARRAY: out[0] = c->va_color.enabled; return 1;
    case GL_COLOR_ARRAY_SIZE: out[0] = c->va_color.size; return 1;
    case GL_COLOR_ARRAY_TYPE: out[0] = c->va_color.type; return 1;
    case GL_COLOR_ARRAY_STRIDE: out[0] = c->va_color.stride; return 1;
    case GL_NORMAL_ARRAY: out[0] = c->va_normal.enabled; return 1;
    case GL_NORMAL_ARRAY_TYPE: out[0] = c->va_normal.type; return 1;
    case GL_NORMAL_ARRAY_STRIDE: out[0] = c->va_normal.stride; return 1;
    case GL_TEXTURE_COORD_ARRAY: out[0] = c->va_tex[c->client_unit].enabled; return 1;
    case GL_TEXTURE_COORD_ARRAY_SIZE: out[0] = c->va_tex[c->client_unit].size; return 1;
    case GL_TEXTURE_COORD_ARRAY_TYPE: out[0] = c->va_tex[c->client_unit].type; return 1;
    case GL_TEXTURE_COORD_ARRAY_STRIDE: out[0] = c->va_tex[c->client_unit].stride; return 1;
    case GL_EDGE_FLAG_ARRAY: out[0] = c->va_edge.enabled; return 1;
    case GL_EDGE_FLAG_ARRAY_STRIDE: out[0] = c->va_edge.stride; return 1;

    /* What this implementation has. */
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS:
        out[0] = 8; return 1;
    case GL_DEPTH_BITS: out[0] = c->depth ? 24 : 0; return 1;
    case GL_STENCIL_BITS: out[0] = c->stencil ? 8 : 0; return 1;
    case GL_INDEX_BITS: case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS:
    case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS: case GL_AUX_BUFFERS:
        out[0] = 0; return 1;
    case GL_SUBPIXEL_BITS: out[0] = 8; return 1;
    case GL_MAX_VIEWPORT_DIMS: out[0] = out[1] = GL_MAX_VIEWPORT; return 2;
    case GL_MAX_MODELVIEW_STACK_DEPTH: out[0] = GL_MAX_MODELVIEW_DEPTH; return 1;
    case GL_MAX_PROJECTION_STACK_DEPTH: out[0] = GL_MAX_PROJECTION_DEPTH; return 1;
    case GL_MAX_TEXTURE_STACK_DEPTH: out[0] = GL_MAX_TEXTURE_DEPTH; return 1;

    /* Display lists. */
    case GL_LIST_BASE: out[0] = c->list_base; return 1;
    case GL_LIST_INDEX: out[0] = gl_list_index(c); return 1;
    case GL_LIST_MODE: out[0] = c->list_mode; return 1;
    case GL_MAX_LIST_NESTING: out[0] = LGL_MAX_LIST_NESTING; return 1;

    /* Attribute stacks. */
    case GL_ATTRIB_STACK_DEPTH: out[0] = c->attrib_depth; return 1;
    case GL_MAX_ATTRIB_STACK_DEPTH: out[0] = LGL_MAX_ATTRIB_DEPTH; return 1;
    case GL_CLIENT_ATTRIB_STACK_DEPTH: out[0] = c->client_attrib_depth; return 1;
    case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: out[0] = LGL_MAX_CLIENT_ATTRIB_DEPTH; return 1;

    /* Selection and feedback. */
    case GL_RENDER_MODE: out[0] = c->render_mode; return 1;
    case GL_NAME_STACK_DEPTH: out[0] = c->name_depth; return 1;
    case GL_MAX_NAME_STACK_DEPTH: out[0] = LGL_MAX_NAME_DEPTH; return 1;
    case GL_SELECTION_BUFFER_SIZE: out[0] = c->select_size; return 1;
    case GL_FEEDBACK_BUFFER_SIZE: out[0] = c->fb_size; return 1;
    case GL_FEEDBACK_BUFFER_TYPE: out[0] = c->fb_type; return 1;

    /* Evaluators. */
    case GL_MAX_EVAL_ORDER: out[0] = LGL_MAX_EVAL_ORDER; return 1;
    case GL_AUTO_NORMAL: out[0] = c->auto_normal; return 1;
    case GL_MAP1_GRID_DOMAIN: out[0] = c->grid1_u1; out[1] = c->grid1_u2; return 2;
    case GL_MAP1_GRID_SEGMENTS: out[0] = c->grid1_n; return 1;
    case GL_MAP2_GRID_DOMAIN:
        out[0] = c->grid2_u1; out[1] = c->grid2_u2; out[2] = c->grid2_v1; out[3] = c->grid2_v2;
        return 4;
    case GL_MAP2_GRID_SEGMENTS: out[0] = c->grid2_un; out[1] = c->grid2_vn; return 2;
    }
    GLboolean *ev = gl_eval_cap(c, pname);  /* the GL_MAP1_* / GL_MAP2_* flags */
    if (ev) {
        out[0] = *ev;
        return 1;
    }
    return 0;
}

/* The whole integer range for [-1, 1]: ((2^32 - 1) c - 1) / 2. */
static GLint color_to_int(double v)
{
    double r = ((4294967295.0 * v) - 1.0) / 2.0;
    if (r > 2147483647.0) r = 2147483647.0;
    if (r < -2147483648.0) r = -2147483648.0;
    return (GLint)r;
}

#define GET_VALUES(ret) \
    GET_CONTEXT(ret); \
    OUTSIDE_BEGIN(ret); \
    double v[16]; \
    int kind; \
    int n = values(c, pname, v, &kind); \
    if (!n) { gl_error(c, GL_INVALID_ENUM); return ret; }

void GLAPIENTRY glGetBooleanv(GLenum pname, GLboolean *params)
{
    GET_VALUES();
    for (int i = 0; i < n; i++)
        params[i] = v[i] != 0.0 ? GL_TRUE : GL_FALSE;
}

void GLAPIENTRY glGetIntegerv(GLenum pname, GLint *params)
{
    GET_VALUES();
    for (int i = 0; i < n; i++)
        params[i] = kind == COLOR ? color_to_int(v[i]) : (GLint)lrint(v[i]);
}

void GLAPIENTRY glGetFloatv(GLenum pname, GLfloat *params)
{
    GET_VALUES();
    for (int i = 0; i < n; i++)
        params[i] = (GLfloat)v[i];
}

void GLAPIENTRY glGetDoublev(GLenum pname, GLdouble *params)
{
    GET_VALUES();
    for (int i = 0; i < n; i++)
        params[i] = v[i];
}
