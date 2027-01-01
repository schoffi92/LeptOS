/* views.c - see app.h: a month, a week, a day, and the small month. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"

/* ---- Bits ------------------------------------------------------------------------ */

static uint32_t on_color(uint32_t c)    /* what can be read on it */
{
    int l = (int)((c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255));
    return l > 1500 ? 0x202020 : 0xFFFFFF;
}

static uint32_t mix(uint32_t a, uint32_t b, int part)   /* part of 256 of a */
{
    uint32_t r = 0;
    for (int s = 0; s <= 16; s += 8) r |= (((a >> s & 255) * (uint32_t)part + (b >> s & 255) * (uint32_t)(256 - part)) >> 8) << s;
    return r;
}

void fit(const char *s, int width, char *out, size_t n)
{
    snprintf(out, n, "%s", s);
    for (char *p = out; *p; p++)
        if (*p == '\n') *p = ' ';
    if (mgf_text_width(out) <= width)
        return;
    size_t k = strlen(out);
    int dots = mgf_text_width("..");
    while (k) {
        do k--;
        while (k && ((unsigned char)out[k] & 0xC0) == 0x80);
        out[k] = 0;
        if (mgf_text_width(out) + dots <= width) break;
    }
    if (k + 3 < n && dots <= width) strcpy(out + k, "..");
}

static void as_time(int64_t clock, struct intl_time *t)
{
    int s = (int)(((clock % DAY) + DAY) % DAY);
    pim_date(clock, &t->year, &t->month, &t->day);
    t->hour = s / 3600;
    t->minute = s / 60 % 60;
    t->second = 0;
}

void hour_text(int64_t clock, char *out, size_t n)
{
    struct intl_time t;
    as_time(clock, &t);
    intl_time_str(out, n, &t, 0);
}

void day_text(int64_t clock, char *out, size_t n)
{
    struct intl_time t;
    as_time(clock, &t);
    intl_date_long(out, n, &t);
}

static void weekday(int64_t clock, const char *format, char *out, size_t n)
{
    struct intl_time t;
    as_time(clock, &t);
    intl_strftime(out, n, format, &t);
}

static int twice(int64_t *last, int x, int y)   /* a double click */
{
    static int lx, ly;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t now = (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
    int is = now - *last < 450 && abs(x - lx) < 5 && abs(y - ly) < 5;
    *last = is ? 0 : now;
    lx = x;
    ly = y;
    return is;
}

/* What is drawn where, for the pointer. */
struct spot { MgfRect r; int hap; };

static int spot_at(const struct spot *s, int n, int x, int y)
{
    for (int i = n - 1; i >= 0; i--)
        if (x >= s[i].r.x && y >= s[i].r.y && x < s[i].r.x + s[i].r.w && y < s[i].r.y + s[i].r.h) return s[i].hap;
    return -1;
}

static void choose(int hap, int64_t day)
{
    int moved = day != cursor;
    chosen = hap;
    if (moved) {
        char *uid = hap >= 0 ? strdup(haps[hap].uid) : NULL;
        int64_t start = hap >= 0 ? haps[hap].start : 0;
        go_to(day);                             /* (may collect them anew) */
        chosen = -1;
        for (int i = 0; uid && i < nhaps; i++)
            if (haps[i].start == start && !strcmp(haps[i].uid, uid)) chosen = i;
        free(uid);
    }
    views_changed();
}

/* The keys all views have. 1: used. */
static int common_key(const MgfEvent *ev, int step_x, int step_y)
{
    if (!ev->pressed || (ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT)))
        return 0;
    if (ev->scancode == 0x1C) {
        if (chosen >= 0) event_open(&haps[chosen]);
        else event_new(cursor + 9 * 3600, 60);
        return 1;
    }
    if (ev->extended && ev->scancode == 0x53 && chosen >= 0) {
        event_delete(&haps[chosen]);
        return 1;
    }
    if (ev->scancode == 0x0F && !(ev->mods & MGF_MOD_CTRL) && nhaps && chosen >= 0 && !(ev->mods & MGF_MOD_SHIFT)) return 0;
    if (!ev->extended)
        return 0;
    int64_t to = cursor;
    switch (ev->scancode) {
    case 0x4B: to -= step_x * DAY; break;
    case 0x4D: to += step_x * DAY; break;
    case 0x48: to -= step_y * DAY; break;
    case 0x50: to += step_y * DAY; break;
    default: return 0;
    }
    if (to != cursor) choose(-1, to);
    return to != cursor || step_y;
}

/* ---- A month ------------------------------------------------------------------------ */

struct month { struct spot *spots; int n; int64_t last; };
static MgfWidget *month_w, *head_w, *body_w, *small_w[4];
static int nsmall;

static void month_cells(MgfWidget *w, int *head, int *cw, int *ch)
{
    MgfRect g = mgf_geometry(w);
    *head = mgf_text_height() + 6;
    *cw = g.w / 7;
    *ch = (g.h - *head) / 6;
}

static void month_paint(MgfWidget *w, MgfPainter *p)
{
    struct month *m = mgf_priv(w);
    int head, cw, ch, lh = mgf_text_height() + 2, W = mgf_paint_width(p), H = mgf_paint_height(p), month, mm;
    char t[300], u[320];
    month_cells(w, &head, &cw, &ch);
    int64_t first = week_start(month_start(cursor)), now = today();
    pim_date(cursor, NULL, &month, NULL);
    mgf_paint_fill(p, 0, 0, W, H, mgf_color(MGF_COLOR_FIELD));
    mgf_paint_fill(p, 0, 0, W, head, mgf_color(MGF_COLOR_STRIP));
    m->n = 0;
    for (int i = 0; i < 7; i++) {
        weekday(first + i * DAY, cw > mgf_text_width("Wednesday") + 8 ? "%A" : "%a", t, sizeof t);
        fit(t, cw - 6, u, sizeof u);
        mgf_paint_text(p, i * cw + 4, 3, u, mgf_color(MGF_COLOR_TEXT));
    }
    for (int i = 0; i < 42; i++) {
        int x = i % 7 * cw, y = head + i / 7 * ch, d, room = (ch - lh - 3) / lh, n = 0, more = 0;
        int cellw = i % 7 == 6 ? W - x : cw;
        int64_t day = first + i * DAY;
        pim_date(day, NULL, &mm, &d);
        uint32_t back = mgf_color(MGF_COLOR_FIELD), ink = mm == month ? mgf_color(MGF_COLOR_TEXT) : mgf_color(MGF_COLOR_DIM);
        if (day == cursor) back = mix(mgf_color(MGF_COLOR_SEL), back, mgf_focused(w) ? 70 : 40);
        mgf_paint_fill(p, x, y, cellw, ch, back);
        mgf_paint_fill(p, x, y, cellw, 1, mgf_color(MGF_COLOR_RULE));
        if (i % 7) mgf_paint_fill(p, x, y, 1, ch, mgf_color(MGF_COLOR_RULE));
        snprintf(t, sizeof t, "%d", d);
        if (day == now) {
            int tw = mgf_text_width(t);
            mgf_paint_fill(p, x + 2, y + 2, tw + 6, lh, mgf_color(MGF_COLOR_PRIMARY));
            ink = mgf_color(MGF_COLOR_PRIMARY_TEXT);
        }
        mgf_paint_text(p, x + 5, y + 3, t, ink);
        int all = 0;
        for (int k = 0; k < nhaps; k++) all += haps[k].start < day + DAY && (haps[k].end > day || haps[k].start >= day);
        for (int k = 0; k < nhaps; k++) {
            const struct happening *h = &haps[k];
            if (h->start >= day + DAY || !(h->end > day || h->start >= day)) continue;
            if (n >= room - (all > room)) {
                more++;
                continue;
            }
            int ey = y + lh + 3 + n++ * lh, bar = h->o.all_day || h->end - h->start >= DAY;
            MgfRect r = { x + 2, ey, cellw - 4, lh - 1 };
            if (bar || k == chosen) mgf_paint_fill(p, r.x, r.y, r.w, r.h, k == chosen ? mgf_color(MGF_COLOR_SEL) : h->color);
            else mgf_paint_fill(p, r.x, r.y + 1, 4, r.h - 2, h->color);
            uint32_t c = k == chosen ? mgf_color(MGF_COLOR_ONSEL) : bar ? on_color(h->color) : mgf_color(MGF_COLOR_TEXT);
            if (!bar && h->start >= day) {
                char hour[40];
                hour_text(h->start, hour, sizeof hour);
                char *full = strstr(hour, ":00 ");      /* "9 AM": there is little room */
                if (full) memmove(full, full + 3, strlen(full + 3) + 1);
                snprintf(t, sizeof t, "%s %.240s", hour, h->title);
            } else snprintf(t, sizeof t, "%.280s", h->title);
            fit(t, r.w - 8, u, sizeof u);
            mgf_paint_text(p, r.x + (bar ? 3 : 7), r.y, u, c);
            struct spot *s = realloc(m->spots, (size_t)(m->n + 1) * sizeof *s);
            if (s) {
                m->spots = s;
                s[m->n++] = (struct spot){ r, k };
            }
        }
        if (more) {
            snprintf(t, sizeof t, ngettext("%d more", "%d more", (unsigned)more), more);
            fit(t, cellw - 8, u, sizeof u);
            mgf_paint_text(p, x + 7, y + lh + 3 + n * lh, u, mgf_color(MGF_COLOR_DIM));
        }
    }
}

static int month_event(MgfWidget *w, const MgfEvent *ev)
{
    struct month *m = mgf_priv(w);
    if (ev->type == MGF_EV_KEY) return common_key(ev, 1, 7);
    if (ev->type == MGF_EV_WHEEL) {
        int y, mo;
        pim_date(cursor, &y, &mo, NULL);
        choose(-1, pim_day(y, mo + (ev->wheel > 0 ? 1 : -1), 1));
        return 1;
    }
    if (ev->type != MGF_EV_PRESS)
        return 0;
    int head, cw, ch;
    month_cells(w, &head, &cw, &ch);
    if (ev->y < head || cw < 1 || ch < 1)
        return 1;
    int col = ev->x / cw, row = (ev->y - head) / ch, hap = spot_at(m->spots, m->n, ev->x, ev->y);
    int64_t day = week_start(month_start(cursor)) + ((row > 5 ? 5 : row) * 7 + (col > 6 ? 6 : col)) * DAY;
    int again = ev->button == 1 && twice(&m->last, ev->x, ev->y);
    choose(hap, day);
    if (again) {
        if (chosen >= 0) event_open(&haps[chosen]);
        else event_new(day + 9 * 3600, 60);
    }
    return ev->button == 1;
}

static void month_destroy(MgfWidget *w) { free(((struct month *)mgf_priv(w))->spots); }
static void month_init(MgfWidget *w) { mgf_set_flags(w, MGF_FOCUSABLE, 1); }
static void month_hint(MgfWidget *w, int *a, int *b) { (void)w; *a = 560; *b = 420; }

MgfWidget *month_new(MgfWidget *parent)
{
    static const MgfClass c = { .name = "month", .priv_size = sizeof(struct month), .init = month_init, .destroy = month_destroy, .paint = month_paint, .event = month_event, .size_hint = month_hint };
    return month_w = mgf_widget_new(parent, &c);
}

/* ---- Days with their hours -------------------------------------------------------------- */

#define HOUR 44                         /* pixels */
static MgfWidget *days_area;

static int ndays(void) { return view == V_DAY ? 1 : 7; }
static int64_t first_day(void) { return view == V_DAY ? cursor : week_start(cursor); }
static int margin(void) { return mgf_text_width("12:00 PM") + 10; }
static int long_one(const struct happening *h) { return h->o.all_day || h->end - h->start >= DAY; }

static void column(int i, int *x, int *w)
{
    int all = mgf_geometry(body_w).w - margin(), n = ndays();
    *x = margin() + i * all / n;
    *w = (i + 1) * all / n - i * all / n;
}

struct days { struct spot *spots; int n; int64_t last; };

static void add_spot(struct days *d, MgfRect r, int hap)
{
    struct spot *s = realloc(d->spots, (size_t)(d->n + 1) * sizeof *s);
    if (!s)
        return;
    d->spots = s;
    s[d->n++] = (struct spot){ r, hap };
}

/* In which line each long one stands: apart from those it meets. */
static int lines_of(int *line)
{
    int64_t from = first_day(), to = from + ndays() * DAY;
    int most = 0;
    for (int i = 0; i < nhaps; i++) {
        line[i] = -1;
        if (!long_one(&haps[i]) || haps[i].start >= to || haps[i].end <= from) continue;
        for (int l = 0; line[i] < 0; l++) {
            int free_ = 1;
            for (int k = 0; k < i; k++)
                if (line[k] == l && haps[k].start < haps[i].end && haps[i].start < haps[k].end) free_ = 0;
            if (free_) line[i] = l;
        }
        if (line[i] + 1 > most) most = line[i] + 1;
    }
    return most;
}

static void head_hint(MgfWidget *w, int *a, int *b)
{
    int *line = malloc((size_t)(nhaps + 1) * sizeof *line), lh = mgf_text_height() + 3, n = line ? lines_of(line) : 0;
    (void)w;
    free(line);
    *a = 400;
    *b = lh + 6 + (n > 6 ? 6 : n) * lh + 3;
}

static void head_paint(MgfWidget *w, MgfPainter *p)
{
    struct days *d = mgf_priv(w);
    int W = mgf_paint_width(p), H = mgf_paint_height(p), lh = mgf_text_height() + 3, x, cw;
    char t[300], u[320];
    int64_t from = first_day(), now = today();
    d->n = 0;
    mgf_paint_fill(p, 0, 0, W, H, mgf_color(MGF_COLOR_STRIP));
    for (int i = 0; i < ndays(); i++) {
        column(i, &x, &cw);
        int64_t day = from + i * DAY;
        if (view == V_DAY) day_text(day, t, sizeof t);
        else weekday(day, "%a %-d", t, sizeof t);
        if (day == now) mgf_paint_fill(p, x, 0, cw, lh + 3, mgf_color(MGF_COLOR_PRIMARY));
        else if (day == cursor && view == V_WEEK) mgf_paint_fill(p, x, 0, cw, lh + 3, mix(mgf_color(MGF_COLOR_SEL), mgf_color(MGF_COLOR_STRIP), 70));
        if (i) mgf_paint_fill(p, x, 0, 1, H, mgf_color(MGF_COLOR_RULE));
        if (view == V_DAY && day == now) {
            size_t k = strlen(t);
            snprintf(t + k, sizeof t - k, " (%s)", _("today"));
        }
        fit(t, cw - 6, u, sizeof u);
        mgf_paint_text(p, x + 5, 3, u, mgf_color(day == now ? MGF_COLOR_PRIMARY_TEXT : MGF_COLOR_TEXT));
    }
    int *line = malloc((size_t)(nhaps + 1) * sizeof *line);
    if (line) lines_of(line);
    for (int i = 0; line && i < nhaps; i++) {
        if (line[i] < 0 || line[i] > 5) continue;
        const struct happening *h = &haps[i];
        int a = h->start <= from ? 0 : (int)((h->start - from) / DAY), b = (int)((h->end - from - 1) / DAY), x2, w2;
        if (b >= ndays()) b = ndays() - 1;
        column(a, &x, &cw);
        column(b, &x2, &w2);
        MgfRect r = { x + 2, lh + 5 + line[i] * lh, x2 + w2 - x - 4, lh - 1 };
        mgf_paint_fill(p, r.x, r.y, r.w, r.h, i == chosen ? mgf_color(MGF_COLOR_SEL) : h->color);
        fit(h->title, r.w - 8, u, sizeof u);
        mgf_paint_text(p, r.x + 4, r.y + 1, u, i == chosen ? mgf_color(MGF_COLOR_ONSEL) : on_color(h->color));
        add_spot(d, r, i);
    }
    free(line);
    mgf_paint_fill(p, 0, H - 1, W, 1, mgf_color(MGF_COLOR_RULE));
}

static int day_at(int x)
{
    int cx, cw, n = ndays();
    for (int i = 0; i < n; i++) {
        column(i, &cx, &cw);
        if (x < cx + cw) return i;
    }
    return n - 1;
}

static int head_event(MgfWidget *w, const MgfEvent *ev)
{
    struct days *d = mgf_priv(w);
    if (ev->type != MGF_EV_PRESS || ev->x < margin())
        return 0;
    int64_t day = first_day() + day_at(ev->x) * DAY;
    int hap = spot_at(d->spots, d->n, ev->x, ev->y), again = ev->button == 1 && twice(&d->last, ev->x, ev->y);
    choose(hap, day);
    mgf_set_focus(body_w);
    if (again) {
        if (chosen >= 0) event_open(&haps[chosen]);
        else event_new(day, 0);
    }
    return ev->button == 1;
}

static void body_hint(MgfWidget *w, int *a, int *b) { (void)w; *a = 300; *b = 24 * HOUR + 1; }

static void body_paint(MgfWidget *w, MgfPainter *p)
{
    struct days *d = mgf_priv(w);
    int W = mgf_paint_width(p), H = mgf_paint_height(p), x, cw, lh = mgf_text_height();
    char t[300], u[320];
    int64_t from = first_day(), now = now_clock();
    d->n = 0;
    mgf_paint_fill(p, 0, 0, W, H, mgf_color(MGF_COLOR_FIELD));
    for (int h = 0; h < 24; h++) {
        mgf_paint_fill(p, margin() - 4, h * HOUR, W, 1, mgf_color(MGF_COLOR_RULE));
        hour_text((int64_t)h * 3600, t, sizeof t);
        if (h) mgf_paint_text(p, margin() - 8 - mgf_text_width(t), h * HOUR - lh / 2, t, mgf_color(MGF_COLOR_DIM));
    }
    int *col = malloc((size_t)(nhaps + 1) * 2 * sizeof *col), *many = col ? col + nhaps + 1 : NULL;
    for (int i = 0; i < ndays(); i++) {
        int64_t day = from + i * DAY;
        column(i, &x, &cw);
        mgf_paint_fill(p, x, 0, 1, H, mgf_color(MGF_COLOR_RULE));
        /* Those that meet stand side by side: a group ends where nothing goes on. */
        int64_t end = 0;
        int begin = 0, most = 0;
        for (int k = 0; col && k <= nhaps; k++) {
            int mine = k < nhaps && !long_one(&haps[k]) && haps[k].start < day + DAY && (haps[k].end > day || haps[k].start >= day);
            if (k < nhaps) col[k] = -1;
            if (k == nhaps || (mine && haps[k].start >= end)) {
                for (int q = begin; q < k; q++)
                    if (col[q] >= 0) many[q] = most;
                begin = k;
                most = 0;
            }
            if (!mine) continue;
            int64_t e = haps[k].end > haps[k].start + 1500 ? haps[k].end : haps[k].start + 1500;
            for (int c = 0; col[k] < 0; c++) {
                int free_ = 1;
                for (int q = begin; q < k; q++) {
                    int64_t qe = haps[q].end > haps[q].start + 1500 ? haps[q].end : haps[q].start + 1500;
                    if (col[q] == c && qe > haps[k].start) free_ = 0;
                }
                if (free_) col[k] = c;
            }
            if (col[k] + 1 > most) most = col[k] + 1;
            if (e > end) end = e;
        }
        for (int k = 0; col && k < nhaps; k++) {
            if (col[k] < 0) continue;
            const struct happening *h = &haps[k];
            int64_t a = h->start < day ? 0 : h->start - day, b = h->end > day + DAY ? DAY : h->end - day;
            int y = (int)(a * HOUR / 3600), y2 = (int)(b * HOUR / 3600), room = cw - 8;
            if (y2 < y + lh + 2) y2 = y + lh + 2;
            MgfRect r = { x + 2 + col[k] * room / many[k], y + 1, (col[k] + 1) * room / many[k] - col[k] * room / many[k] - 1, y2 - y - 1 };
            uint32_t back = k == chosen ? mgf_color(MGF_COLOR_SEL) : h->color, ink = k == chosen ? mgf_color(MGF_COLOR_ONSEL) : on_color(h->color);
            mgf_paint_fill(p, r.x, r.y, r.w, r.h, back);
            mgf_paint_fill(p, r.x, r.y, 3, r.h, mix(back, 0, 170));
            char hour[40];
            hour_text(h->start, hour, sizeof hour);
            if (r.h >= 2 * lh + 2) {
                fit(h->title, r.w - 8, u, sizeof u);
                mgf_paint_text(p, r.x + 5, r.y + 1, u, ink);
                snprintf(t, sizeof t, "%s%s%.200s", hour, *h->place ? ", " : "", h->place);
                fit(t, r.w - 8, u, sizeof u);
                mgf_paint_text(p, r.x + 5, r.y + 1 + lh, u, ink);
            } else {
                snprintf(t, sizeof t, "%s %.240s", hour, h->title);
                fit(t, r.w - 8, u, sizeof u);
                mgf_paint_text(p, r.x + 5, r.y + 1, u, ink);
            }
            add_spot(d, r, k);
        }
        if (now >= day && now < day + DAY) {
            int y = (int)((now - day) * HOUR / 3600);
            mgf_paint_fill(p, x, y - 1, cw, 2, 0xD03030);
        }
    }
    free(col);
}

static int body_event(MgfWidget *w, const MgfEvent *ev)
{
    struct days *d = mgf_priv(w);
    if (ev->type == MGF_EV_KEY) return common_key(ev, 1, 0);
    if (ev->type != MGF_EV_PRESS)
        return 0;
    int64_t day = first_day() + day_at(ev->x) * DAY;
    int hap = spot_at(d->spots, d->n, ev->x, ev->y), again = ev->button == 1 && twice(&d->last, ev->x, ev->y);
    choose(hap, day);
    if (again) {
        if (chosen >= 0) event_open(&haps[chosen]);
        else event_new(day + (int64_t)(ev->y * 2 / HOUR) * 1800, 60);
    }
    return ev->button == 1;
}

static void days_destroy(MgfWidget *w) { free(((struct days *)mgf_priv(w))->spots); }

MgfWidget *days_new(MgfWidget *parent)
{
    static const MgfClass h = { .name = "dayshead", .priv_size = sizeof(struct days), .destroy = days_destroy, .paint = head_paint, .event = head_event, .size_hint = head_hint };
    static const MgfClass b = { .name = "days", .priv_size = sizeof(struct days), .init = month_init, .destroy = days_destroy, .paint = body_paint, .event = body_event, .size_hint = body_hint };
    MgfWidget *col = mgf_vbox(parent);
    mgf_set_margins(col, 0);
    mgf_set_spacing(col, 0);
    head_w = mgf_widget_new(col, &h);
    days_area = mgf_scrollarea(col);
    mgf_set_stretch(days_area, 1);
    MgfWidget *in = mgf_vbox(col);              /* (a layout is given the area's width) */
    mgf_set_margins(in, 0);
    body_w = mgf_widget_new(in, &b);
    mgf_scrollarea_set_widget(days_area, in);
    return col;
}

void days_show_hour(int hour) { mgf_scrollarea_scroll_to(days_area, 0, hour * HOUR - 8); }

/* ---- The small month ------------------------------------------------------------------------ */

struct small { int64_t *day, month; void (*picked)(int64_t); };

static void small_cells(MgfWidget *w, int *cw, int *lh)
{
    MgfRect g = mgf_geometry(w);
    *cw = g.w / 7;
    *lh = g.h / 8;
}

static void small_paint(MgfWidget *w, MgfPainter *p)
{
    struct small *s = mgf_priv(w);
    int W = mgf_paint_width(p), H = mgf_paint_height(p), cw, lh, y, m, d, mm, th = mgf_text_height();
    char t[80], u[90];
    small_cells(w, &cw, &lh);
    mgf_paint_fill(p, 0, 0, W, H, mgf_color(MGF_COLOR_FIELD));
    mgf_paint_fill(p, 0, 0, W, lh, mgf_color(MGF_COLOR_STRIP));
    pim_date(s->month, &y, &m, NULL);
    struct intl_time it = { .year = y, .month = m, .day = 1 };
    intl_strftime(t, sizeof t, "%B %Y", &it);
    fit(t, W - 2 * cw, u, sizeof u);
    mgf_paint_text(p, (W - mgf_text_width(u)) / 2, (lh - th) / 2, u, mgf_color(MGF_COLOR_TEXT));
    mgf_paint_text(p, cw / 2 - 3, (lh - th) / 2, "<", mgf_color(MGF_COLOR_TEXT));
    mgf_paint_text(p, W - cw / 2 - 3, (lh - th) / 2, ">", mgf_color(MGF_COLOR_TEXT));
    int64_t first = week_start(s->month), now = today();
    for (int i = 0; i < 7; i++) {
        weekday(first + i * DAY, "%a", t, sizeof t);
        t[(unsigned char)*t >= 0xC0 ? 2 : 1] = 0;       /* its first letter */
        mgf_paint_text(p, i * cw + (cw - mgf_text_width(t)) / 2, lh + (lh - th) / 2, t, mgf_color(MGF_COLOR_DIM));
    }
    for (int i = 0; i < 42; i++) {
        int64_t day = first + i * DAY;
        int x = i % 7 * cw, yy = (2 + i / 7) * lh;
        pim_date(day, NULL, &mm, &d);
        uint32_t ink = mgf_color(mm == m ? MGF_COLOR_TEXT : MGF_COLOR_DIM);
        if (day == *s->day) {
            mgf_paint_fill(p, x, yy, cw, lh, mgf_color(MGF_COLOR_SEL));
            ink = mgf_color(MGF_COLOR_ONSEL);
        }
        if (day == now) mgf_paint_frame(p, x, yy, cw, lh, 1, mgf_color(MGF_COLOR_PRIMARY));
        snprintf(t, sizeof t, "%d", d);
        mgf_paint_text(p, x + (cw - mgf_text_width(t)) / 2, yy + (lh - th) / 2, t, ink);
    }
    mgf_paint_frame(p, 0, 0, W, H, 1, mgf_color(MGF_COLOR_RULE));
}

static int small_event(MgfWidget *w, const MgfEvent *ev)
{
    struct small *s = mgf_priv(w);
    int cw, lh, y, m;
    small_cells(w, &cw, &lh);
    pim_date(s->month, &y, &m, NULL);
    int step = 0;
    if (ev->type == MGF_EV_WHEEL) step = ev->wheel > 0 ? 1 : -1;
    else if (ev->type != MGF_EV_PRESS || ev->button != 1 || cw < 1 || lh < 1) return 0;
    else if (ev->y < lh) step = ev->x < cw ? -1 : ev->x >= 6 * cw ? 1 : 0;
    else if (ev->y >= 2 * lh) {
        int row = ev->y / lh - 2, col = ev->x / cw;
        s->picked(week_start(s->month) + ((row > 5 ? 5 : row) * 7 + (col > 6 ? 6 : col)) * DAY);
        return 1;
    }
    if (step) {
        s->month = pim_day(y, m + step, 1);
        mgf_update(w);
    }
    return 1;
}

static void small_hint(MgfWidget *w, int *a, int *b) { (void)w; *a = 7 * (mgf_text_width("30") + 8); *b = 8 * (mgf_text_height() + 3); }
static void small_gone(MgfWidget *w)
{
    for (int i = 0; i < nsmall; i++)
        if (small_w[i] == w) small_w[i] = small_w[--nsmall];
}

MgfWidget *small_new(MgfWidget *parent, int64_t *day, void (*picked)(int64_t))
{
    static const MgfClass c = { .name = "smallmonth", .priv_size = sizeof(struct small), .paint = small_paint, .event = small_event, .size_hint = small_hint, .destroy = small_gone };
    MgfWidget *w = mgf_widget_new(parent, &c);
    struct small *s = mgf_priv(w);
    s->day = day;
    s->month = month_start(*day);
    s->picked = picked;
    if (nsmall < 4) small_w[nsmall++] = w;
    return w;
}

void views_changed(void)
{
    if (month_w) mgf_update(month_w);
    if (head_w) mgf_update(head_w);
    if (body_w) mgf_update(body_w);
    for (int i = 0; i < nsmall; i++) {
        struct small *s = mgf_priv(small_w[i]);
        if (s->day == &cursor) s->month = month_start(cursor);
        mgf_update(small_w[i]);
    }
}
