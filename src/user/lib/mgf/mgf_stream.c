/*
 * mgf_stream.c - the stream control: a picture the program draws itself
 * and shows again and again (a game, a film, a camera), at its own size or
 * scaled to the control.
 *
 * The program's pixels are the back buffer and the window's the front one:
 * nothing it draws is seen before mgf_stream_show. libgfx's gfx_scale goes
 * straight from one to the other, without a copy in between.
 */
#include "mgf_internal.h"

struct stream {
    const uint32_t *pixels;     /* the program's; NULL: none */
    int width, height, stride;
    int fit;                    /* GFX_FIT_* */
    int smooth;
    uint32_t border;
};

static const MgfClass stream_class;

static struct stream *of(const MgfWidget *w)
{
    return w && w->cls == &stream_class ? w->priv : NULL;
}

static MgfRect place(const struct stream *s, int w, int h)
{
    MgfRect r = { 0, 0, 0, 0 };
    if (s->pixels)
        gfx_fit(s->width, s->height, w, h, s->fit, &r.x, &r.y, &r.w, &r.h);
    return r;
}

static void stream_init(MgfWidget *w)
{
    struct stream *s = w->priv;
    s->fit = GFX_FIT_KEEP;
    s->smooth = 1;
}

static void stream_paint(MgfWidget *w, MgfPainter *p)
{
    struct stream *s = w->priv;
    int wd = p->width, ht = p->height;
    MgfRect r = place(s, wd, ht);
    if (r.w <= 0 || r.h <= 0) {
        mgf_paint_fill(p, 0, 0, wd, ht, s->border);
        return;
    }
    /* Only the bars beside the picture: filling under it would be wasted. */
    mgf_paint_fill(p, 0, 0, wd, r.y, s->border);
    mgf_paint_fill(p, 0, r.y + r.h, wd, ht - r.y - r.h, s->border);
    mgf_paint_fill(p, 0, r.y, r.x, r.h, s->border);
    mgf_paint_fill(p, r.x + r.w, r.y, wd - r.x - r.w, r.h, s->border);
    struct gfx_box clip = { p->clip.x, p->clip.y, p->clip.w, p->clip.h };
    gfx_scale(p->gw, &clip, p->ox + r.x, p->oy + r.y, r.w, r.h, s->pixels, s->width, s->height,
              s->stride, s->smooth);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static void stream_hint(MgfWidget *w, int *width, int *height)
{
    struct stream *s = w->priv;
    *width = s->pixels ? s->width : 0;
    *height = s->pixels ? s->height : 0;
}

static const MgfClass stream_class = { "stream", sizeof(struct stream), stream_init, NULL,
                                       stream_paint, NULL, stream_hint, NULL, NULL };

MgfWidget *mgf_stream(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &stream_class) : NULL;
}

int mgf_stream_set_pixels(MgfWidget *w, const uint32_t *pixels, int width, int height, int stride)
{
    struct stream *s = of(w);
    if (!s) return -1;
    if (stride == 0) stride = width;
    if (pixels && (width <= 0 || height <= 0 || stride < width)) return -1;
    int resized = !pixels != !s->pixels || (pixels && (width != s->width || height != s->height));
    s->pixels = pixels;
    s->width = pixels ? width : 0;
    s->height = pixels ? height : 0;
    s->stride = pixels ? stride : 0;
    if (resized) mgf_relayout(w->parent ? w->parent : w);
    mgf_update(w);
    return 0;
}

void mgf_stream_set_scale(MgfWidget *w, int scale)
{
    struct stream *s = of(w);
    if (!s) return;
    int kind = scale & ~MGF_SCALE_SHARP;
    s->fit = kind == MGF_SCALE_NONE ? GFX_FIT_NONE : kind == MGF_SCALE_FILL ? GFX_FIT_FILL
                                                                            : GFX_FIT_KEEP;
    s->smooth = !(scale & MGF_SCALE_SHARP);
    mgf_update(w);
}

void mgf_stream_set_border(MgfWidget *w, uint32_t color)
{
    struct stream *s = of(w);
    if (!s) return;
    s->border = color;
    mgf_update(w);
}

void mgf_stream_show(MgfWidget *w)
{
    struct stream *s = of(w);
    if (!s || !s->pixels) return;
    MgfRect r = place(s, w->r.w, w->r.h);
    mgf_update_rect(w, r.x, r.y, r.w, r.h);
}

int mgf_stream_at(MgfWidget *w, int x, int y, int *px, int *py)
{
    struct stream *s = of(w);
    if (!s) return 0;
    MgfRect r = place(s, w->r.w, w->r.h);
    if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) return 0;
    if (px) *px = (int)((int64_t)(x - r.x) * s->width / r.w);
    if (py) *py = (int)((int64_t)(y - r.y) * s->height / r.h);
    return 1;
}
