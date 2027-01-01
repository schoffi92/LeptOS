/*
 * mgf_image.c - the image control: a picture from a file, loaded by
 * libimage.so (PNG, JPEG, GIF, BMP, TGA, PNM, WebP), drawn centred at its
 * own size and blended over the background.
 */
#include "mgf_internal.h"
#include "image.h"

struct picture { struct image *img; };

static void image_paint(MgfWidget *w, MgfPainter *p)
{
    struct picture *pic = w->priv;
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p);
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    if (!pic->img) return;
    int iw = pic->img->width, ih = pic->img->height;
    mgf_paint_rgba(p, (wd - iw) / 2, (ht - ih) / 2, iw, ih, pic->img->pixels, iw, ih);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static void image_hint(MgfWidget *w, int *width, int *height)
{
    struct picture *pic = w->priv;
    *width = pic->img ? pic->img->width : 0;
    *height = pic->img ? pic->img->height : 0;
}

static void image_destroy(MgfWidget *w)
{
    struct picture *pic = w->priv;
    if (pic->img) image_free(pic->img);
}

static const MgfClass image_class = { "image", sizeof(struct picture), NULL, image_destroy,
                                      image_paint, NULL, image_hint, NULL, NULL };

int mgf_image_set(MgfWidget *w, const char *path)
{
    if (w->cls != &image_class) return IMAGE_EINVAL;
    struct picture *pic = w->priv;
    struct image *img = NULL;
    int err = 0;
    if (path) {
        img = image_load(path, &err);
        if (!img) return err;
    }
    if (pic->img) image_free(pic->img);
    pic->img = img;
    mgf_relayout(w->parent ? w->parent : w);
    mgf_update(w);
    return 0;
}

MgfWidget *mgf_image(MgfWidget *parent, const char *path)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &image_class) : NULL;
    if (w && path) mgf_image_set(w, path);
    return w;
}
