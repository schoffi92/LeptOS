/*
 * mgf_scroll.c - scroll bars and the scroll area.
 *
 * A scroll bar here is not a widget: lists, trees and the scroll area
 * draw one (struct mgf_sbar) in a strip of their own and pass it their
 * mouse events. It has a track and a thumb, no arrow buttons: the wheel
 * and the keys do the fine steps.
 */
#include <stdint.h>
#include "mgf_internal.h"
#include <rat.h>

int mgf_sbar_thickness(void)
{
    int t = mgf_text_height() * 3 / 4;
    return t < 12 ? 12 : t;
}

int mgf_sbar_needed(const struct mgf_sbar *s) { return s->total > s->page; }

static int max_pos(const struct mgf_sbar *s)
{
    return s->total > s->page ? s->total - s->page : 0;
}

void mgf_sbar_set(struct mgf_sbar *s, int total, int page)
{
    s->total = total < 0 ? 0 : total;
    s->page = page < 1 ? 1 : page;
    if (s->pos > max_pos(s)) s->pos = max_pos(s);
    if (s->pos < 0) s->pos = 0;
}

int mgf_sbar_scroll(struct mgf_sbar *s, int pos)
{
    if (pos > max_pos(s)) pos = max_pos(s);
    if (pos < 0) pos = 0;
    if (pos == s->pos) return 0;
    s->pos = pos;
    return 1;
}

/* The thumb, along the bar: its start and length. */
static void thumb(const struct mgf_sbar *s, int *at, int *len)
{
    int t = mgf_sbar_thickness();
    if (s->total <= 0 || s->total <= s->page) { *at = 0; *len = s->len; return; }
    *len = (int)((long long)s->len * s->page / s->total);
    if (*len < t) *len = t;
    if (*len > s->len) *len = s->len;
    int room = s->len - *len, mp = max_pos(s);
    *at = mp > 0 ? (int)((long long)room * s->pos / mp) : 0;
}

void mgf_sbar_paint(const struct mgf_sbar *s, MgfPainter *p)
{
    int t = mgf_sbar_thickness(), at, len;
    thumb(s, &at, &len);
    if (s->vertical) {
        mgf_paint_fill(p, s->x, s->y, t, s->len, mgf_theme.sb_track);
        mgf_paint_fill(p, s->x + 2, s->y + at + 1, t - 4, len - 2, mgf_theme.sb_thumb);
        if (mgf_theme.outlined)
            mgf_paint_frame(p, s->x + 2, s->y + at + 1, t - 4, len - 2, 1, mgf_theme.ink);
    } else {
        mgf_paint_fill(p, s->x, s->y, s->len, t, mgf_theme.sb_track);
        mgf_paint_fill(p, s->x + at + 1, s->y + 2, len - 2, t - 4, mgf_theme.sb_thumb);
        if (mgf_theme.outlined)
            mgf_paint_frame(p, s->x + at + 1, s->y + 2, len - 2, t - 4, 1, mgf_theme.ink);
    }
}

int mgf_sbar_hit(const struct mgf_sbar *s, int x, int y)
{
    int t = mgf_sbar_thickness();
    if (s->vertical) return x >= s->x && x < s->x + t && y >= s->y && y < s->y + s->len;
    return y >= s->y && y < s->y + t && x >= s->x && x < s->x + s->len;
}

int mgf_sbar_press(struct mgf_sbar *s, int x, int y)
{
    int at, len, along = s->vertical ? y - s->y : x - s->x;
    thumb(s, &at, &len);
    if (along >= at && along < at + len) {      /* the thumb: drag it */
        s->drag = 1 + along;
        s->drag_pos = s->pos;
        return 0;
    }
    /* The track: a page towards the press. */
    return mgf_sbar_scroll(s, s->pos + (along < at ? -s->page : s->page));
}

int mgf_sbar_move(struct mgf_sbar *s, int x, int y)
{
    if (!s->drag) return 0;
    int at, len, along = s->vertical ? y - s->y : x - s->x;
    thumb(s, &at, &len);
    int room = s->len - len, moved = along - (s->drag - 1);
    if (room <= 0) return 0;
    return mgf_sbar_scroll(s, s->drag_pos + (int)((long long)moved * max_pos(s) / room));
}

void mgf_sbar_release(struct mgf_sbar *s) { s->drag = 0; }

uint64_t mgf_now_ms(void) { return (uint64_t)sys_clock() / 1000000; }

int mgf_double_click(uint64_t *last_ms, int *last_key, int key)
{
    uint64_t now = gfx_event_ms();       /* when it was pressed, not handled */
    int dbl = *last_key == key && *last_ms && now - *last_ms < 400;
    *last_ms = dbl ? 0 : now;           /* a third press starts again */
    *last_key = key;
    return dbl;
}

/* ---- The scroll area ---------------------------------------------------- */

/* Its children: the view (a plain widget the content sits in, clipped to
   it); the scroll bars are drawn by the area in the strips beside. */
struct scrollarea {
    MgfWidget *view;
    MgfWidget *content;
    struct mgf_sbar h, v;
};

static void view_paint(MgfWidget *w, MgfPainter *p)
{
    (void)w;
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), mgf_theme.bg);
}

static const MgfClass view_class = { "scrollview", 0, NULL, NULL, view_paint, NULL, NULL, NULL,
                                     NULL };

static void place_content(struct scrollarea *a)
{
    if (!a->content) return;
    MgfRect r = mgf_geometry(a->content);
    mgf_set_geometry(a->content, -a->h.pos, -a->v.pos, r.w, r.h);
}

static void area_layout(MgfWidget *w)
{
    struct scrollarea *a = w->priv;
    int t = mgf_sbar_thickness(), W = w->r.w, H = w->r.h;
    int cw = 0, ch = 0;
    if (a->content) {
        mgf_size_hint(a->content, &cw, &ch);
        MgfRect r = mgf_geometry(a->content);
        if (!a->content->cls || !a->content->cls->layout) {   /* keeps its own size */
            if (r.w > cw) cw = r.w;
            if (r.h > ch) ch = r.h;
        }
    }
    /* Which bars: one may make room for the other run out. */
    int need_v = ch > H, need_h = cw > W - (need_v ? t : 0);
    if (need_h && !need_v) need_v = ch > H - t;
    int vw = W - (need_v ? t : 0), vh = H - (need_h ? t : 0);
    if (vw < 0) vw = 0;
    if (vh < 0) vh = 0;
    mgf_set_geometry(a->view, 0, 0, vw, vh);
    if (cw < vw) cw = vw;                       /* at least the view */
    if (ch < vh) ch = vh;
    mgf_sbar_set(&a->h, need_h ? cw : 0, vw);
    mgf_sbar_set(&a->v, need_v ? ch : 0, vh);
    a->v.x = vw; a->v.y = 0; a->v.len = vh;
    a->h.x = 0;  a->h.y = vh; a->h.len = vw;
    if (a->content)     /* the pass lays it out next (layout_tree: top down) */
        mgf_set_geometry(a->content, -a->h.pos, -a->v.pos, cw, ch);
}

static void area_paint(MgfWidget *w, MgfPainter *p)
{
    struct scrollarea *a = w->priv;
    int t = mgf_sbar_thickness();
    if (mgf_sbar_needed(&a->v)) mgf_sbar_paint(&a->v, p);
    if (mgf_sbar_needed(&a->h)) mgf_sbar_paint(&a->h, p);
    if (mgf_sbar_needed(&a->v) && mgf_sbar_needed(&a->h))
        mgf_paint_fill(p, a->v.x, a->h.y, t, t, mgf_theme.bg);     /* the corner */
}

static void scrolled(MgfWidget *w, struct scrollarea *a)
{
    place_content(a);
    mgf_update(w);
}

static int area_event(MgfWidget *w, const MgfEvent *ev)
{
    struct scrollarea *a = w->priv;
    switch (ev->type) {
    case MGF_EV_PRESS:
        if (mgf_sbar_needed(&a->v) && mgf_sbar_hit(&a->v, ev->x, ev->y)) {
            if (mgf_sbar_press(&a->v, ev->x, ev->y)) scrolled(w, a);
            return 1;
        }
        if (mgf_sbar_needed(&a->h) && mgf_sbar_hit(&a->h, ev->x, ev->y)) {
            if (mgf_sbar_press(&a->h, ev->x, ev->y)) scrolled(w, a);
            return 1;
        }
        return 0;
    case MGF_EV_MOVE:
        if (mgf_sbar_move(&a->v, ev->x, ev->y) | mgf_sbar_move(&a->h, ev->x, ev->y))
            scrolled(w, a);
        return a->v.drag || a->h.drag;
    case MGF_EV_RELEASE:
        mgf_sbar_release(&a->v);
        mgf_sbar_release(&a->h);
        return 0;
    case MGF_EV_WHEEL: {
        int step = 3 * mgf_text_height();
        int r = (ev->mods & MGF_MOD_SHIFT) || !mgf_sbar_needed(&a->v)
              ? mgf_sbar_scroll(&a->h, a->h.pos + ev->wheel * step)
              : mgf_sbar_scroll(&a->v, a->v.pos + ev->wheel * step);
        if (r) scrolled(w, a);
        return 1;
    }
    }
    return 0;
}

static void area_init(MgfWidget *w)
{
    struct scrollarea *a = w->priv;
    a->v.vertical = 1;
    a->view = mgf_widget_new(w, &view_class);
}

static void area_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 10 * mgf_text_height();
    *height = 8 * mgf_text_height();
}

static const MgfClass area_class = { "scrollarea", sizeof(struct scrollarea), area_init, NULL,
                                     area_paint, area_event, area_hint, area_layout, NULL };

MgfWidget *mgf_scrollarea(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &area_class) : NULL;
}

void mgf_scroll_forget(MgfWidget *content)
{
    MgfWidget *v = content->parent, *w = v && v->cls == &view_class ? v->parent : NULL;
    struct scrollarea *a = w && w->cls == &area_class ? w->priv : NULL;
    if (!a || a->content != content) return;
    a->content = NULL;
    mgf_relayout(w);
    mgf_update(w);
}

void mgf_scrollarea_set_widget(MgfWidget *w, MgfWidget *content)
{
    if (w->cls != &area_class || !content) return;
    struct scrollarea *a = w->priv;
    mgf_reparent(content, a->view);
    a->content = content;
    mgf_relayout(w);
}

void mgf_scrollarea_scroll_to(MgfWidget *w, int x, int y)
{
    if (w->cls != &area_class) return;
    struct scrollarea *a = w->priv;
    if (w->win && w->win->need_layout) mgf_layout_window(w->win);
    if (mgf_sbar_scroll(&a->h, x) | mgf_sbar_scroll(&a->v, y)) scrolled(w, a);
}

void mgf_scrollarea_offset(MgfWidget *w, int *x, int *y)
{
    struct scrollarea *a = w->cls == &area_class ? w->priv : NULL;
    if (x) *x = a ? a->h.pos : 0;
    if (y) *y = a ? a->v.pos : 0;
}
