/*
 * Contexts (<GL/lept.h>), errors, glEnable/glDisable, glGetString,
 * glFinish/glFlush, glHint.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "gl_internal.h"

__thread gl_context *gl_current;

void gl_error(gl_context *c, GLenum e)
{
    if (c->error == GL_NO_ERROR)
        c->error = e;
}

/* ---- buffers ----------------------------------------------------------- */

static int alloc_buffers(gl_context *c, int width, int height)
{
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (width > GL_MAX_VIEWPORT || height > GL_MAX_VIEWPORT)
        return -1;
    size_t n = (size_t)width * height;
    uint32_t *color = malloc(n * sizeof *color);
    float *depth = (c->flags & LGL_DEPTH) ? malloc(n * sizeof *depth) : NULL;
    uint8_t *stencil = (c->flags & LGL_STENCIL) ? malloc(n) : NULL;
    if (!color || ((c->flags & LGL_DEPTH) && !depth) || ((c->flags & LGL_STENCIL) && !stencil)) {
        free(color);
        free(depth);
        free(stencil);
        return -1;
    }
    free(c->color);
    free(c->depth);
    free(c->stencil);
    c->color = color;
    c->depth = depth;
    c->stencil = stencil;
    c->width = width;
    c->height = height;
    /* Defined contents anyway: black, far, 0. */
    memset(color, 0, n * sizeof *color);
    if (depth)
        for (size_t i = 0; i < n; i++)
            depth[i] = 1.0f;
    if (stencil)
        memset(stencil, 0, n);
    return 0;
}

/* GL's initial state (the tables in chapter 6 of the GL 1.1 spec). */
static void init_state(gl_context *c)
{
    c->error = GL_NO_ERROR;
    c->cur_color[0] = c->cur_color[1] = c->cur_color[2] = c->cur_color[3] = 1.0f;
    c->cur_normal[2] = 1.0f;
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++) {
        c->unit[u].cur_tex[3] = 1.0f;
        c->unit[u].raster_tex[3] = 1.0f;
        c->va_tex[u].size = 4;
        c->va_tex[u].type = GL_FLOAT;
    }
    c->cur_edge = GL_TRUE;

    gl_matrix_init(c);

    c->near_val = 0.0f;
    c->far_val = 1.0f;

    c->shade_model = GL_SMOOTH;
    c->cull_face = GL_BACK;
    c->front_face = GL_CCW;
    c->poly_mode[0] = c->poly_mode[1] = GL_FILL;
    c->point_size = 1.0f;
    c->point_min = 0.0f;
    c->point_max = GL_MAX_POINT_SIZE;
    c->point_fade = 1.0f;
    c->point_atten[0] = 1.0f;
    c->line_width = 1.0f;

    c->depth_func = GL_LESS;
    c->depth_mask = GL_TRUE;
    c->color_mask[0] = c->color_mask[1] = c->color_mask[2] = c->color_mask[3] = GL_TRUE;
    gl_update_color_mask(c);

    c->clear_depth = 1.0f;

    c->va_vertex.size = 4;  c->va_vertex.type = GL_FLOAT;
    c->va_color.size = 4;   c->va_color.type = GL_FLOAT;
    c->va_normal.size = 3;  c->va_normal.type = GL_FLOAT;
    c->va_edge.size = 1;    c->va_edge.type = GL_UNSIGNED_BYTE;

    for (int i = 0; i < 5; i++)
        c->hint[i] = GL_DONT_CARE;
    c->dither = GL_TRUE;

    c->stipple_factor = 1;
    c->stipple_pattern = 0xFFFF;
    for (int i = 0; i < 32; i++)
        c->poly_stipple_mask[i] = 0xFFFFFFFFu;

    gl_texture_init(c);
    gl_light_init(c);
    gl_select_init(c);
    gl_eval_init(c);
    c->draw_buffer = c->read_buffer = GL_BACK;
    gl_update_color_mask(c);    /* GL_NONE is 0: the mask needs the real buffer */

    c->fog_mode = GL_EXP;
    c->fog_density = 1.0f;
    c->fog_end = 1.0f;

    c->sc_w = c->width;
    c->sc_h = c->height;
    c->alpha_func = GL_ALWAYS;
    c->stencil_func = GL_ALWAYS;
    c->stencil_value_mask = c->stencil_write_mask = 0xFFFFFFFFu;
    c->stencil_fail = c->stencil_zfail = c->stencil_zpass = GL_KEEP;
    c->blend_src = GL_ONE;
    c->blend_dst = GL_ZERO;
    c->logic_op_mode = GL_COPY;

    c->pack.alignment = c->unpack.alignment = 4;
    c->red_scale = c->green_scale = c->blue_scale = c->alpha_scale = c->depth_scale = 1.0f;
    for (int k = 0; k < 4; k++) {
        c->pixel_map[k][0] = 0.0f;
        c->pixel_map_size[k] = 1;
    }
    c->zoom_x = c->zoom_y = 1.0f;
    c->raster_pos[3] = 1.0f;
    c->raster_color[0] = c->raster_color[1] = c->raster_color[2] = c->raster_color[3] = 1.0f;
    c->raster_valid = GL_TRUE;
}

LGLcontext *lglCreateContext(int width, int height, int flags)
{
    gl_context *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->flags = flags & (LGL_DEPTH | LGL_STENCIL);
    if (alloc_buffers(c, width, height) < 0) {
        free(c);
        return NULL;
    }
    init_state(c);
    /* LEPTOS_GL_POST: a post-processing chain for every context a program
       makes (lglSetPost), so a program gets effects without knowing of
       them. One that is not taken is said once, on stderr. */
    const char *post = getenv("LEPTOS_GL_POST");
    if (post && *post && lglSetPost(c, post) < 0) {
        static int said;
        if (!said++)
            fprintf(stderr, "libGL: LEPTOS_GL_POST=\"%s\" not taken (see docs/opengl.md)%s\n",
                    post, c->depth ? "" : "; fog and dof need a depth buffer");
    }
    return c;
}

void lglDestroyContext(LGLcontext *c)
{
    if (!c)
        return;
    if (gl_current == c)
        gl_current = NULL;
    gl_bands_free(c);                   /* what waited is not drawn: it is going */
    free(c->color);
    free(c->depth);
    free(c->stencil);
    free(c->verts);
    gl_list_free_all(c);
    gl_attrib_free_all(c);
    gl_eval_free(c);
    gl_texture_free(c);
    gl_post_free(c);
    free(c);
}

int lglMakeCurrent(LGLcontext *c)
{
    if (gl_current && gl_current != c && gl_current->ntris)
        gl_bands_flush(gl_current);     /* finished before it is left */
    if (!c) {
        int was = gl_current != NULL;
        gl_current = NULL;
        return was ? 0 : -1;
    }
    gl_current = c;
    if (!c->made_current) {
        c->made_current = 1;
        c->vp_x = c->vp_y = 0;
        c->vp_w = c->width;
        c->vp_h = c->height;
    }
    return 0;
}

LGLcontext *lglGetCurrentContext(void)
{
    return gl_current;
}

int lglResizeBuffers(LGLcontext *c, int width, int height)
{
    if (!c)
        return -1;
    if (width == c->width && height == c->height)
        return 0;
    gl_bands_flush(c);                  /* into the old buffers, before they go */
    return alloc_buffers(c, width, height);
}

void lglGetBufferSize(LGLcontext *c, int *width, int *height)
{
    if (width) *width = c ? c->width : 0;
    if (height) *height = c ? c->height : 0;
}

void lglCopyToXRGB(LGLcontext *c, uint32_t *dst, int stride, int width, int height)
{
    if (!c || !dst)
        return;
    gl_bands_flush(c);                  /* every triangle in before it is shown */
    int w = width < c->width ? width : c->width;
    int h = height < c->height ? height : c->height;
    if (c->post || c->post_fn) {        /* through the post-processing chain */
        gl_post_copy(c, dst, stride, w, h);
        return;
    }
    for (int y = 0; y < h; y++) {
        const uint32_t *src = c->color + (size_t)(c->height - 1 - y) * c->width;
        uint32_t *out = dst + (size_t)y * stride;
        for (int x = 0; x < w; x++)
            out[x] = src[x] & 0x00FFFFFFu;
    }
}

void lglSwapWindow(LGLcontext *c, struct gfx_window *w)
{
    if (!c || !w || !w->pixels)
        return;
    lglCopyToXRGB(c, w->pixels, w->width, w->width, w->height);
    int cw = w->width < c->width ? w->width : c->width;
    int ch = w->height < c->height ? w->height : c->height;
    gfx_damage(w, 0, 0, cw, ch);
    gfx_show(w);
}

void (*lglGetProcAddress(const char *name))(void)
{
    if (!name || strncmp(name, "gl", 2))
        return NULL;
    /* Every GL function is an exported symbol of this library. Asked of the
       library itself: a program may have a variable of its own by that name
       (the pointer it is asking for). */
    static void *self;
    if (!self)
        self = dlopen("libGL.so.1", RTLD_NOW);
    void *p = dlsym(self ? self : RTLD_DEFAULT, name);
    void (*f)(void);
    memcpy(&f, &p, sizeof f);
    return f;
}

/* ---- errors, strings, hints -------------------------------------------- */

GLenum GLAPIENTRY glGetError(void)
{
    GET_CONTEXT(GL_NO_ERROR);
    OUTSIDE_BEGIN(0);
    GLenum e = c->error;
    c->error = GL_NO_ERROR;
    return e;
}

const GLubyte *GLAPIENTRY glGetString(GLenum name)
{
    GET_CONTEXT(NULL);
    OUTSIDE_BEGIN(NULL);
    switch (name) {
    case GL_VENDOR:     return (const GLubyte *)"LeptOS";
    case GL_RENDERER:   return (const GLubyte *)"LeptOS software rasterizer";
    case GL_VERSION:    return (const GLubyte *)"1.1 LeptOS";
    case GL_EXTENSIONS: return (const GLubyte *)
        "GL_ARB_multitexture GL_EXT_texture_env_combine GL_EXT_texture_env_add "
        "GL_ARB_point_parameters GL_EXT_point_parameters GL_EXT_compiled_vertex_array "
        "GL_SGIS_generate_mipmap GL_SGIS_texture_edge_clamp GL_EXT_texture_edge_clamp "
        "GL_EXT_bgra";
    }
    gl_error(c, GL_INVALID_ENUM);
    return NULL;
}

void GLAPIENTRY glFinish(void)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
    /* Every command is done when it returns. */
}

void GLAPIENTRY glFlush(void)
{
    GET_CONTEXT();
    OUTSIDE_BEGIN();
}

void GLAPIENTRY glHint(GLenum target, GLenum mode)
{
    GET_CONTEXT();
    LIST_SAVE(OP_HINT, AE(target), AE(mode));
    OUTSIDE_BEGIN();
    if (mode != GL_FASTEST && mode != GL_NICEST && mode != GL_DONT_CARE) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    switch (target) {
    case GL_PERSPECTIVE_CORRECTION_HINT: c->hint[0] = mode; break;
    case GL_POINT_SMOOTH_HINT:           c->hint[1] = mode; break;
    case GL_LINE_SMOOTH_HINT:            c->hint[2] = mode; break;
    case GL_POLYGON_SMOOTH_HINT:         c->hint[3] = mode; break;
    case GL_FOG_HINT:                    c->hint[4] = mode; break;
    default: gl_error(c, GL_INVALID_ENUM);
    }
}

/* ---- glEnable, glDisable, glIsEnabled ----------------------------------- */

/* The flag a capability is kept in; &ignored for one accepted that nothing
   acts on yet (other_slot keeps its value); NULL if it is not a
   capability. */
static GLboolean ignored;

static GLboolean *cap_flag(gl_context *c, GLenum cap)
{
    GLboolean *ev = gl_eval_cap(c, cap);    /* GL_MAP1_*, GL_MAP2_*, GL_AUTO_NORMAL */
    if (ev)
        return ev;
    switch (cap) {
    case GL_DEPTH_TEST: return &c->depth_test;
    case GL_CULL_FACE:  return &c->cull;
    case GL_NORMALIZE:  return &c->normalize;
    case GL_DITHER:     return &c->dither;
    case GL_TEXTURE_1D: return &TU(c)->tex1d_on;
    case GL_TEXTURE_2D: return &TU(c)->tex2d_on;
    case GL_BLEND:      return &c->blend;
    case GL_ALPHA_TEST: return &c->alpha_test;
    case GL_STENCIL_TEST: return &c->stencil_test;
    case GL_SCISSOR_TEST: return &c->scissor_test;
    case GL_FOG:        return &c->fog;
    case GL_LINE_STIPPLE: return &c->line_stipple;
    case GL_POLYGON_STIPPLE: return &c->poly_stipple;
    case GL_POLYGON_OFFSET_FILL: return &c->offset_fill;
    case GL_POLYGON_OFFSET_LINE: return &c->offset_line;
    case GL_POLYGON_OFFSET_POINT: return &c->offset_point;
    case GL_COLOR_LOGIC_OP: return &c->logic_op;
    case GL_TEXTURE_GEN_S: return &TU(c)->texgen[0].on;
    case GL_TEXTURE_GEN_T: return &TU(c)->texgen[1].on;
    case GL_TEXTURE_GEN_R: return &TU(c)->texgen[2].on;
    case GL_TEXTURE_GEN_Q: return &TU(c)->texgen[3].on;
    case GL_LIGHTING:   return &c->lighting;
    case GL_COLOR_MATERIAL: return &c->color_material;
    case GL_LIGHT0: case GL_LIGHT1: case GL_LIGHT2: case GL_LIGHT3:
    case GL_LIGHT4: case GL_LIGHT5: case GL_LIGHT6: case GL_LIGHT7:
        return &c->light[cap - GL_LIGHT0].on;
    case GL_CLIP_PLANE0: case GL_CLIP_PLANE1: case GL_CLIP_PLANE2:
    case GL_CLIP_PLANE3: case GL_CLIP_PLANE4: case GL_CLIP_PLANE5:
        return &c->user_plane_on[cap - GL_CLIP_PLANE0];
    /* Accepted, no effect (smoothing is a hint GL lets us ignore; there
       is no colour-index mode). */
    case GL_POINT_SMOOTH: case GL_LINE_SMOOTH: case GL_POLYGON_SMOOTH:
    case GL_INDEX_LOGIC_OP:
        return &ignored;
    }
    return NULL;
}

/* The capabilities accepted but not acted on yet: what glIsEnabled says. */
static GLboolean *other_slot(gl_context *c, GLenum cap)
{
    for (int i = 0; i < c->n_other_caps; i++)
        if (c->other_caps[i].cap == cap)
            return &c->other_caps[i].on;
    if (c->n_other_caps == GL_MAX_OTHER_CAPS)
        return NULL;
    c->other_caps[c->n_other_caps].cap = cap;
    c->other_caps[c->n_other_caps].on = GL_FALSE;
    return &c->other_caps[c->n_other_caps++].on;
}

static void set_cap(GLenum cap, GLboolean on)
{
    GET_CONTEXT();
    LIST_SAVE(on ? OP_ENABLE : OP_DISABLE, AE(cap));
    OUTSIDE_BEGIN();
    GLboolean *f = cap_flag(c, cap);
    if (!f) {
        gl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (f == &ignored && !(f = other_slot(c, cap)))
        return;
    *f = on;
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + LGL_MAX_CLIP_PLANES) {
        c->user_planes = 0;
        for (int i = 0; i < LGL_MAX_CLIP_PLANES; i++)
            if (c->user_plane_on[i])
                c->user_planes |= 64u << i;
    }
    if (cap == GL_COLOR_MATERIAL && on)
        gl_color_material_update(c);    /* it takes the current colour at once */
}

void GLAPIENTRY glEnable(GLenum cap)  { set_cap(cap, GL_TRUE); }
void GLAPIENTRY glDisable(GLenum cap) { set_cap(cap, GL_FALSE); }

GLboolean GLAPIENTRY glIsEnabled(GLenum cap)
{
    GET_CONTEXT(GL_FALSE);
    OUTSIDE_BEGIN(GL_FALSE);
    switch (cap) {          /* the client-side arrays */
    case GL_VERTEX_ARRAY:        return c->va_vertex.enabled;
    case GL_COLOR_ARRAY:         return c->va_color.enabled;
    case GL_NORMAL_ARRAY:        return c->va_normal.enabled;
    case GL_TEXTURE_COORD_ARRAY: return c->va_tex[c->client_unit].enabled;
    case GL_EDGE_FLAG_ARRAY:     return c->va_edge.enabled;
    case GL_INDEX_ARRAY:         return GL_FALSE;
    }
    GLboolean *f = cap_flag(c, cap);
    if (!f) {
        gl_error(c, GL_INVALID_ENUM);
        return GL_FALSE;
    }
    if (f == &ignored && !(f = other_slot(c, cap)))
        return GL_FALSE;
    return *f;
}
