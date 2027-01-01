/*
 * glPushAttrib/glPopAttrib and glPushClientAttrib/glPopClientAttrib.
 *
 * glPushAttrib keeps a copy of the whole context and the mask; glPopAttrib
 * copies back only the state of the groups the mask named (the tables of
 * chapter 6 of the GL 1.1 spec say which state is in which group). Texture
 * objects are kept by name, not by pointer: one may be deleted between the
 * push and the pop.
 */
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"

struct gl_attrib {
    GLbitfield mask;
    gl_context saved;
    /* Each unit's 1D and 2D bindings, and their parameters. */
    GLuint tex_name[LGL_MAX_TEXTURE_UNITS][2];
    struct gl_texture tex_params[LGL_MAX_TEXTURE_UNITS][2];
};

void gl_attrib_free_all(gl_context *c)
{
    while (c->attrib_depth > 0)
        free(c->attrib_stack[--c->attrib_depth]);
}

void GLAPIENTRY glPushAttrib(GLbitfield mask)
{
    GET_CONTEXT();
    LIST_SAVE(OP_PUSH_ATTRIB, AU(mask));
    OUTSIDE_BEGIN();
    if (c->attrib_depth >= LGL_MAX_ATTRIB_DEPTH) {
        gl_error(c, GL_STACK_OVERFLOW);
        return;
    }
    struct gl_attrib *a = malloc(sizeof *a);
    if (!a) { gl_error(c, GL_OUT_OF_MEMORY); return; }
    a->mask = mask;
    memcpy(&a->saved, c, sizeof *c);
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
        a->tex_name[u][0] = c->unit[u].bound_1d->name;
        a->tex_name[u][1] = c->unit[u].bound_2d->name;
        a->tex_params[u][0] = *c->unit[u].bound_1d;
        a->tex_params[u][1] = *c->unit[u].bound_2d;
    }
    c->attrib_stack[c->attrib_depth++] = a;
}

#define RESTORE(field) memcpy(&c->field, &s->field, sizeof c->field)

/* The flags glEnable sets (GL_ENABLE_BIT). */
static void restore_enables(gl_context *c, const gl_context *s)
{
    RESTORE(alpha_test); RESTORE(auto_normal); RESTORE(blend);
    RESTORE(user_plane_on); RESTORE(user_planes); RESTORE(color_material);
    RESTORE(cull); RESTORE(depth_test); RESTORE(dither); RESTORE(fog);
    for (int i = 0; i < LGL_MAX_LIGHTS; i++)
        c->light[i].on = s->light[i].on;
    RESTORE(lighting); RESTORE(line_stipple); RESTORE(logic_op);
    RESTORE(map1_on); RESTORE(map2_on); RESTORE(normalize);
    RESTORE(offset_fill); RESTORE(offset_line); RESTORE(offset_point);
    RESTORE(poly_stipple); RESTORE(scissor_test); RESTORE(stencil_test);
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
        c->unit[u].tex1d_on = s->unit[u].tex1d_on;
        c->unit[u].tex2d_on = s->unit[u].tex2d_on;
        for (int i = 0; i < 4; i++)
            c->unit[u].texgen[i].on = s->unit[u].texgen[i].on;
    }
    RESTORE(other_caps); RESTORE(n_other_caps);    /* the smoothing flags */
}

/* Unit u's binding of target i (0: 1D, 1: 2D), and that texture's
   parameters. */
static void restore_texture(gl_context *c, const struct gl_attrib *a, int u, int i)
{
    GLenum target = i ? GL_TEXTURE_2D : GL_TEXTURE_1D;
    struct gl_texture *t = gl_texture_lookup(c, target, a->tex_name[u][i]);
    if (!t)                         /* deleted since: back to the default */
        t = gl_texture_lookup(c, target, 0);
    if (i) c->unit[u].bound_2d = t;
    else   c->unit[u].bound_1d = t;
    if (t->name != a->tex_name[u][i])
        return;
    const struct gl_texture *p = &a->tex_params[u][i];
    t->min_filter = p->min_filter;
    t->mag_filter = p->mag_filter;
    t->wrap_s = p->wrap_s;
    t->wrap_t = p->wrap_t;
    memcpy(t->border_color, p->border_color, sizeof t->border_color);
    t->priority = p->priority;
    gl_texture_params_changed(t);
}

void GLAPIENTRY glPopAttrib(void)
{
    GET_CONTEXT();
    LIST_SAVE0(OP_POP_ATTRIB);
    OUTSIDE_BEGIN();
    if (c->attrib_depth == 0) {
        gl_error(c, GL_STACK_UNDERFLOW);
        return;
    }
    struct gl_attrib *a = c->attrib_stack[--c->attrib_depth];
    const gl_context *s = &a->saved;
    GLbitfield m = a->mask;

    if (m & GL_CURRENT_BIT) {
        RESTORE(cur_color); RESTORE(cur_normal);
        RESTORE(cur_index); RESTORE(cur_edge);
        RESTORE(raster_pos); RESTORE(raster_color);
        for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
            RESTORE(unit[u].cur_tex);
            RESTORE(unit[u].raster_tex);
        }
        RESTORE(raster_distance); RESTORE(raster_valid);
    }
    if (m & GL_POINT_BIT) {
        RESTORE(point_size);
        RESTORE(point_min); RESTORE(point_max);
        RESTORE(point_fade); RESTORE(point_atten);
    }
    if (m & GL_LINE_BIT) {
        RESTORE(line_width); RESTORE(line_stipple);
        RESTORE(stipple_factor); RESTORE(stipple_pattern);
    }
    if (m & GL_POLYGON_BIT) {
        RESTORE(cull); RESTORE(cull_face); RESTORE(front_face); RESTORE(poly_mode);
        RESTORE(poly_stipple); RESTORE(offset_fill); RESTORE(offset_line);
        RESTORE(offset_point); RESTORE(offset_factor); RESTORE(offset_units);
    }
    if (m & GL_POLYGON_STIPPLE_BIT)
        RESTORE(poly_stipple_mask);
    if (m & GL_PIXEL_MODE_BIT) {
        RESTORE(red_scale); RESTORE(red_bias); RESTORE(green_scale); RESTORE(green_bias);
        RESTORE(blue_scale); RESTORE(blue_bias); RESTORE(alpha_scale); RESTORE(alpha_bias);
        RESTORE(depth_scale); RESTORE(depth_bias);
        RESTORE(index_shift); RESTORE(index_offset);
        RESTORE(map_color); RESTORE(map_stencil);
        RESTORE(zoom_x); RESTORE(zoom_y); RESTORE(read_buffer);
    }
    if (m & GL_LIGHTING_BIT) {
        RESTORE(color_material); RESTORE(color_material_face); RESTORE(color_material_mode);
        RESTORE(lighting); RESTORE(light); RESTORE(material);
        RESTORE(light_model_ambient); RESTORE(local_viewer); RESTORE(two_side);
        RESTORE(shade_model);
    }
    if (m & GL_FOG_BIT) {
        RESTORE(fog); RESTORE(fog_mode); RESTORE(fog_color);
        RESTORE(fog_density); RESTORE(fog_start); RESTORE(fog_end);
        c->hint[4] = s->hint[4];
    }
    if (m & GL_DEPTH_BUFFER_BIT) {
        RESTORE(depth_test); RESTORE(depth_func); RESTORE(clear_depth); RESTORE(depth_mask);
    }
    if (m & GL_STENCIL_BUFFER_BIT) {
        RESTORE(stencil_test); RESTORE(stencil_func); RESTORE(stencil_ref);
        RESTORE(stencil_value_mask); RESTORE(stencil_write_mask);
        RESTORE(stencil_fail); RESTORE(stencil_zfail); RESTORE(stencil_zpass);
        RESTORE(clear_stencil);
    }
    if (m & GL_VIEWPORT_BIT) {
        RESTORE(vp_x); RESTORE(vp_y); RESTORE(vp_w); RESTORE(vp_h);
        RESTORE(near_val); RESTORE(far_val);
    }
    if (m & GL_TRANSFORM_BIT) {
        RESTORE(matrix_mode);       /* cur_stack: at the end */
        RESTORE(user_plane); RESTORE(user_plane_on); RESTORE(user_planes);
        RESTORE(normalize);
    }
    if (m & GL_ENABLE_BIT)
        restore_enables(c, s);
    if (m & GL_COLOR_BUFFER_BIT) {
        RESTORE(alpha_test); RESTORE(alpha_func); RESTORE(alpha_ref);
        RESTORE(blend); RESTORE(blend_src); RESTORE(blend_dst);
        RESTORE(dither); RESTORE(draw_buffer);
        RESTORE(logic_op); RESTORE(logic_op_mode);
        RESTORE(clear_color); RESTORE(color_mask);
    }
    if (m & GL_HINT_BIT)
        RESTORE(hint);
    if (m & GL_EVAL_BIT) {
        RESTORE(map1_on); RESTORE(map2_on); RESTORE(auto_normal);
        RESTORE(grid1_n); RESTORE(grid1_u1); RESTORE(grid1_u2);
        RESTORE(grid2_un); RESTORE(grid2_vn);
        RESTORE(grid2_u1); RESTORE(grid2_u2); RESTORE(grid2_v1); RESTORE(grid2_v2);
    }
    if (m & GL_LIST_BIT)
        RESTORE(list_base);
    if (m & GL_TEXTURE_BIT) {
        for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
            RESTORE(unit[u].tex1d_on); RESTORE(unit[u].tex2d_on);
            RESTORE(unit[u].env_mode); RESTORE(unit[u].env_color);
            RESTORE(unit[u].texgen); RESTORE(unit[u].combine);
            restore_texture(c, a, u, 0);
            restore_texture(c, a, u, 1);
        }
        RESTORE(active_unit);
        gl_update_combine(c);
    }
    if (m & GL_SCISSOR_BIT) {
        RESTORE(scissor_test);
        RESTORE(sc_x); RESTORE(sc_y); RESTORE(sc_w); RESTORE(sc_h);
    }
    /* The matrix glMatrixMode chose: the active unit's texture matrix may
       be another unit's now. */
    c->cur_stack = c->matrix_mode == GL_PROJECTION ? &c->projection :
                   c->matrix_mode == GL_TEXTURE ? &TU(c)->matrix : &c->modelview;
    gl_update_color_mask(c);
    gl_color_material_update(c);        /* the material follows the colour that is back */
    free(a);
}

void GLAPIENTRY glPushClientAttrib(GLbitfield mask)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (c->client_attrib_depth >= LGL_MAX_CLIENT_ATTRIB_DEPTH) {
        gl_error(c, GL_STACK_OVERFLOW);
        return;
    }
    struct gl_client_attrib *a = &c->client_attrib[c->client_attrib_depth++];
    a->mask = mask;
    a->pack = c->pack;
    a->unpack = c->unpack;
    a->va_vertex = c->va_vertex;
    a->va_color = c->va_color;
    a->va_normal = c->va_normal;
    memcpy(a->va_tex, c->va_tex, sizeof a->va_tex);
    a->va_edge = c->va_edge;
    a->client_unit = c->client_unit;
}

void GLAPIENTRY glPopClientAttrib(void)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    if (c->client_attrib_depth == 0) {
        gl_error(c, GL_STACK_UNDERFLOW);
        return;
    }
    const struct gl_client_attrib *a = &c->client_attrib[--c->client_attrib_depth];
    if (a->mask & GL_CLIENT_PIXEL_STORE_BIT) {
        c->pack = a->pack;
        c->unpack = a->unpack;
    }
    if (a->mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
        c->va_vertex = a->va_vertex;
        c->va_color = a->va_color;
        c->va_normal = a->va_normal;
        memcpy(c->va_tex, a->va_tex, sizeof c->va_tex);
        c->va_edge = a->va_edge;
        c->client_unit = a->client_unit;
    }
}
