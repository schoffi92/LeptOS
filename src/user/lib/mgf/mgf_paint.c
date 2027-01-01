/*
 * mgf_paint.c - painting: the tree walk, and the painter a class draws
 * with.
 *
 * A widget draws in its own coordinates, and only inside its clip: the
 * part of the window being painted, cut down to the widget and to each of
 * its parents. Fills are clipped by arithmetic. Text and the theme's
 * drawings (ui_button) cannot be told a clip, only the window's edges:
 * they are drawn into a scratch window the size of the clip, which starts
 * as a copy of the pixels there and is copied back after.
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"

/* ---- The scratch window ------------------------------------------------- */

static uint32_t *scratch;
static size_t scratch_cap;      /* pixels */

/* A gfx_window over the painter's clip, holding a copy of its pixels:
   draw into it at (window x - clip.x, window y - clip.y), then
   scratch_end. NULL if there is no memory (nothing is drawn). */
static struct gfx_window *scratch_begin(MgfPainter *p, struct gfx_window *sw)
{
    if (p->clip.w <= 0 || p->clip.h <= 0) return NULL;     /* nothing to draw */
    size_t n = (size_t)p->clip.w * p->clip.h;
    if (n > scratch_cap) {
        uint32_t *b = realloc(scratch, n * sizeof *b);
        if (!b) return NULL;
        scratch = b;
        scratch_cap = n;
    }
    memset(sw, 0, sizeof *sw);
    sw->pixels = scratch;
    sw->width = p->clip.w;
    sw->height = p->clip.h;
    sw->font = p->gw->font;
    for (int y = 0; y < p->clip.h; y++)
        memcpy(&scratch[(size_t)y * p->clip.w],
               &p->gw->pixels[(size_t)(p->clip.y + y) * p->gw->width + p->clip.x],
               p->clip.w * sizeof(uint32_t));
    return sw;
}

static void scratch_end(MgfPainter *p)
{
    for (int y = 0; y < p->clip.h; y++)
        memcpy(&p->gw->pixels[(size_t)(p->clip.y + y) * p->gw->width + p->clip.x],
               &scratch[(size_t)y * p->clip.w], p->clip.w * sizeof(uint32_t));
}

struct gfx_window *mgf_paint_gfx_begin(MgfPainter *p, struct gfx_window *sw, int *dx, int *dy)
{
    if (p->clip.w <= 0 || p->clip.h <= 0 || !scratch_begin(p, sw)) return NULL;
    *dx = p->ox - p->clip.x;
    *dy = p->oy - p->clip.y;
    return sw;
}

void mgf_paint_gfx_end(MgfPainter *p) { scratch_end(p); }

MgfPainter mgf_paint_sub(const MgfPainter *p, int x, int y, int width, int height)
{
    MgfPainter s = *p;
    MgfRect r = { p->ox + x, p->oy + y, width, height };
    s.clip = mgf_rect_intersect(p->clip, r);
    return s;
}

/* ---- What a class draws with ------------------------------------------- */

int mgf_paint_width(const MgfPainter *p) { return p->width; }
int mgf_paint_height(const MgfPainter *p) { return p->height; }

void mgf_paint_fill(MgfPainter *p, int x, int y, int width, int height, uint32_t color)
{
    MgfRect r = { p->ox + x, p->oy + y, width, height };
    r = mgf_rect_intersect(r, p->clip);
    if (r.w > 0 && r.h > 0)
        gfx_fill(p->gw, r.x, r.y, r.w, r.h, color);
}

void mgf_paint_frame(MgfPainter *p, int x, int y, int width, int height, int t, uint32_t color)
{
    if (t * 2 >= width || t * 2 >= height) {
        mgf_paint_fill(p, x, y, width, height, color);
        return;
    }
    mgf_paint_fill(p, x, y, width, t, color);
    mgf_paint_fill(p, x, y + height - t, width, t, color);
    mgf_paint_fill(p, x, y + t, t, height - 2 * t, color);
    mgf_paint_fill(p, x + width - t, y + t, t, height - 2 * t, color);
}

static int text_scale(void)
{
    return mgf_font && mgf_font->mode == GFX_FONT_GRAY ? 1 : 2;
}

int mgf_text_width(const char *s)
{
    struct gfx_window w;
    memset(&w, 0, sizeof w);
    w.font = mgf_font;
    return gfx_text_width(&w, s, text_scale());
}

int mgf_text_height(void)
{
    return (mgf_font ? mgf_font->height : 8) * text_scale();
}

int mgf_paint_text(MgfPainter *p, int x, int y, const char *s, uint32_t color)
{
    int tw = mgf_text_width(s), th = mgf_text_height();
    MgfRect box = { p->ox + x, p->oy + y, tw, th };
    MgfRect in = mgf_rect_intersect(box, p->clip);
    if (in.w <= 0 || in.h <= 0)
        return tw;
    if (in.w == box.w && in.h == box.h) {       /* all of it inside: no copy */
        gfx_text(p->gw, box.x, box.y, s, color, text_scale());
        return tw;
    }
    struct gfx_window sw;
    if (scratch_begin(p, &sw)) {
        gfx_text(&sw, box.x - p->clip.x, box.y - p->clip.y, s, color, text_scale());
        scratch_end(p);
    }
    return tw;
}

void mgf_paint_button(MgfPainter *p, int x, int y, int width, int height, const char *label,
                      int flags)
{
    struct gfx_window sw;
    if (!scratch_begin(p, &sw)) return;
    int bx = p->ox + x - p->clip.x, by = p->oy + y - p->clip.y;
    if (flags & MGF_BUTTON_PRESSED) { bx++; by++; }     /* it sinks a pixel */
    ui_button(&sw, &mgf_theme, bx, by, width, height, label, (flags & MGF_BUTTON_PRIMARY) != 0,
              text_scale());
    scratch_end(p);
    if (flags & MGF_BUTTON_DISABLED)
        mgf_paint_fade(p, x, y, width, height);
}

void mgf_paint_rgba(MgfPainter *p, int x, int y, int width, int height, const uint8_t *rgba,
                    int sw_, int sh)
{
    if (width <= 0 || height <= 0 || sw_ <= 0 || sh <= 0) return;
    struct gfx_window sw;
    if (!scratch_begin(p, &sw)) return;
    gfx_blit(&sw, p->ox + x - p->clip.x, p->oy + y - p->clip.y, width, height, rgba, sw_, sh);
    scratch_end(p);
}

void mgf_paint_fade(MgfPainter *p, int x, int y, int width, int height)
{
    MgfRect r = { p->ox + x, p->oy + y, width, height };
    r = mgf_rect_intersect(r, p->clip);
    uint32_t bg = mgf_theme.bg;
    for (int yy = r.y; yy < r.y + r.h; yy++) {
        uint32_t *row = &p->gw->pixels[(size_t)yy * p->gw->width];
        for (int xx = r.x; xx < r.x + r.w; xx++) {
            uint32_t c = row[xx];
            row[xx] = ((((c >> 16) & 0xFF) + ((bg >> 16) & 0xFF)) / 2) << 16 |
                      ((((c >> 8) & 0xFF) + ((bg >> 8) & 0xFF)) / 2) << 8 |
                      (((c & 0xFF) + (bg & 0xFF)) / 2);
        }
    }
}

uint32_t mgf_color(int which)
{
    const struct ui_theme *t = &mgf_theme;
    switch (which) {
    case MGF_COLOR_BG:           return t->bg;
    case MGF_COLOR_TEXT:         return t->text;
    case MGF_COLOR_DIM:          return t->dim;
    case MGF_COLOR_FIELD:        return t->field;
    case MGF_COLOR_SEL:          return t->sel;
    case MGF_COLOR_ONSEL:        return t->onsel;
    case MGF_COLOR_INK:          return t->ink;
    case MGF_COLOR_STRIP:        return t->strip;
    case MGF_COLOR_RULE:         return t->rule;
    case MGF_COLOR_PRIMARY:      return t->primary;
    case MGF_COLOR_PRIMARY_TEXT: return t->primary_text;
    case MGF_COLOR_BUTTON:       return t->btn;
    case MGF_COLOR_BUTTON_TEXT:  return t->btn_text;
    case MGF_COLOR_CARET:        return t->caret;
    }
    return t->text;
}

/* ---- The tree walk ----------------------------------------------------- */

/* Paint w, whose top-left is (ox, oy) in the window, inside clip (window
   coordinates), then its children on top, each inside w. */
static void paint_widget(struct gfx_window *gw, MgfWidget *w, int ox, int oy, MgfRect clip)
{
    if (!(w->state & MGF_S_VISIBLE)) return;
    MgfRect mine = { ox, oy, w->r.w, w->r.h };
    clip = mgf_rect_intersect(clip, mine);
    if (clip.w <= 0 || clip.h <= 0) return;
    if (w->cls && w->cls->paint) {
        MgfPainter p = { gw, ox, oy, w->r.w, w->r.h, clip };
        w->cls->paint(w, &p);
    }
    for (MgfWidget *c = w->first; c; c = c->next)
        paint_widget(gw, c, ox + c->r.x, oy + c->r.y, clip);
}

void mgf_paint_tree(struct mgf_window *win, MgfRect area)
{
    MgfRect all = { 0, 0, win->gw.width, win->gw.height };
    area = mgf_rect_intersect(area, all);
    if (area.w <= 0 || area.h <= 0) return;
    paint_widget(&win->gw, win->root, 0, 0, area);
}
