/*
 * docview - Documents: DOCX and ODT files to look at (docs/office.md), on
 * MGF. liboffice reads the file and sets it into pages; here are the
 * window, the pages on a scroll area, selecting, finding, links.
 *
 *   docview [FILE]
 *   docview --pdf FILE OUT.pdf         no window: write the pages as a PDF
 *   docview --text FILE                its text
 *   docview --test FILE                checks, on a window never shown
 */
#include <errno.h>
#include <pwd.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "clip.h"
#include "doc.h"
#include "gfx.h"
#include "libintl.h"
#include "mgf.h"
#include "print.h"

#define _(s) gettext(s)
#define N_(s) (s)                       /* marked; translated where shown */

#define GAP     14                      /* between the pages, and around them */
#define CACHED  6                       /* pages kept as pixels */
#define RECENT  8

static MgfWidget *win, *area, *view, *split, *tree, *status, *findbar, *findtext, *zoomlabel;
static MgfMenuItem *item_side;
static OfDoc *doc;
static TlFonts *fonts;
static char path[512];
static double zoom = 1;                 /* 1: 96 dots an inch */
enum { FIT_NO, FIT_WIDTH, FIT_PAGE };
static int fit = FIT_WIDTH;
static long sel_from = -1, sel_to = -1; /* the selection, as it was made; the same place: none */
static int dragging, moved, shown_page = -1, filling;
static char recent[RECENT][512];
static int nrecent;

static struct cached { int page, w, h; double scale; L2dSurface *s; unsigned used; } cache[CACHED];
static unsigned tick;

/* ---- Where the pages lie --------------------------------------------------------- */

static double scale(void) { return zoom * 96 / 72; }

static void page_px(int i, int *w, int *h)
{
    double pw, ph;
    doc_page_size(doc, i, &pw, &ph);
    *w = (int)(pw * scale() + 0.5);
    *h = (int)(ph * scale() + 0.5);
}

/* A page's rectangle in the view. */
static MgfRect page_rect(int i)
{
    MgfRect r = { 0, GAP, 0, 0 };
    for (int k = 0; k <= i; k++) {
        page_px(k, &r.w, &r.h);
        if (k < i)
            r.y += r.h + GAP;
    }
    r.x = (mgf_geometry(view).w - r.w) / 2;
    if (r.x < GAP)
        r.x = GAP;
    return r;
}

/* The page at y in the view (the nearest one). */
static int page_at(int y)
{
    int n = doc ? doc_pages(doc) : 0, top = GAP, w, h;
    for (int i = 0; i < n; i++) {
        page_px(i, &w, &h);
        if (y < top + h + GAP / 2)
            return i;
        top += h + GAP;
    }
    return n - 1;
}

static void forget_pages(void)
{
    for (int i = 0; i < CACHED; i++) {
        l2d_surface_free(cache[i].s);
        cache[i].s = NULL;
    }
}

static const L2dSurface *page_pixels(int i)
{
    int w, h, at = 0;
    page_px(i, &w, &h);
    for (int k = 0; k < CACHED; k++) {
        if (cache[k].s && cache[k].page == i && cache[k].w == w && cache[k].h == h) {
            cache[k].used = ++tick;
            return cache[k].s;
        }
        if (!cache[k].s || (cache[at].s && cache[k].used < cache[at].used))
            at = k;
    }
    struct cached *c = &cache[at];
    l2d_surface_free(c->s);
    c->s = l2d_surface_new(w, h);
    L2dCanvas *cv = c->s ? l2d_canvas_new(c->s) : NULL;
    if (!cv) {
        l2d_surface_free(c->s);
        c->s = NULL;
        return NULL;
    }
    l2d_scale(cv, scale(), scale());
    doc_draw(doc, i, cv);
    l2d_canvas_free(cv);
    c->page = i;
    c->w = w;
    c->h = h;
    c->used = ++tick;
    return c->s;
}

/* ---- The view: the pages -------------------------------------------------------------- */

static void view_hint(MgfWidget *w, int *width, int *height)
{
    int n = doc ? doc_pages(doc) : 0, pw, ph;
    (void)w;
    *width = 0;
    *height = GAP;
    for (int i = 0; i < n; i++) {
        page_px(i, &pw, &ph);
        if (pw + 2 * GAP > *width)
            *width = pw + 2 * GAP;
        *height += ph + GAP;
    }
}

struct marking { struct gfx_window *g; int x, y; uint32_t color; };

/* A selected line: the paper in the theme's colour, the ink as it is. */
static void mark(void *data, double x, double y, double w, double h)
{
    struct marking *m = data;
    int x0 = m->x + (int)(x * scale()), x1 = m->x + (int)((x + w) * scale() + 0.5);
    int y0 = m->y + (int)(y * scale()), y1 = m->y + (int)((y + h) * scale() + 0.5);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)m->g->width) x1 = (int)m->g->width;
    if (y1 > (int)m->g->height) y1 = (int)m->g->height;
    for (int v = y0; v < y1; v++) {
        uint32_t *p = m->g->pixels + (size_t)v * m->g->width;
        for (int u = x0; u < x1; u++) {
            uint32_t out = 0;
            for (int s = 0; s < 24; s += 8) {
                uint32_t c = (m->color >> s & 255) / 2 + 127;   /* half as strong */
                out |= (p[u] >> s & 255) * c / 255 << s;
            }
            p[u] = out;
        }
    }
}

static void view_paint(MgfWidget *w, MgfPainter *p)
{
    struct gfx_window scratch, *g;
    int dx, dy, W = mgf_paint_width(p), H = mgf_paint_height(p);
    (void)w;
    mgf_paint_fill(p, 0, 0, W, H, 0x808080);
    if (!doc) {
        const char *s = _("Open a document: DOCX or ODT");
        mgf_paint_text(p, (W - mgf_text_width(s)) / 2, H / 2 - mgf_text_height(), s, 0xFFFFFF);
        return;
    }
    if (!(g = mgf_paint_gfx_begin(p, &scratch, &dx, &dy)))
        return;
    size_t a = (size_t)(sel_from < sel_to ? sel_from : sel_to), b = (size_t)(sel_from < sel_to ? sel_to : sel_from);
    int gw = (int)g->width, gh = (int)g->height, n = doc_pages(doc);
    for (int i = page_at(-dy); i >= 0 && i < n; i++) {
        MgfRect r = page_rect(i);
        int x = r.x + dx, y = r.y + dy;
        if (y >= gh)
            break;
        if (y + r.h <= 0)
            continue;
        const L2dSurface *s = page_pixels(i);
        if (!s)
            continue;
        int x0 = x < 0 ? 0 : x, x1 = x + r.w > gw ? gw : x + r.w;
        for (int v = y < 0 ? 0 : y; v < y + r.h && v < gh && x1 > x0; v++)
            memcpy(g->pixels + (size_t)v * g->width + x0, s->pixels + (size_t)(v - y) * (size_t)s->stride + (x0 - x),
                   (size_t)(x1 - x0) * 4);
        if (sel_from >= 0 && a != b) {
            struct marking m = { g, x, y, mgf_color(MGF_COLOR_SEL) };
            doc_boxes(doc, i, a, b, mark, &m);
        }
    }
    mgf_paint_gfx_end(p);
}

static void show_state(void)
{
    char s[600];
    int x, y;
    if (!doc) {
        mgf_statusbar_message(status, "");
        return;
    }
    mgf_scrollarea_offset(area, &x, &y);
    int i = page_at(y + mgf_geometry(area).h / 3);
    shown_page = i;
    /* TRANSLATORS: in the status bar: the page shown, and how many there are */
    snprintf(s, sizeof s, _("Page %d of %d"), i + 1, doc_pages(doc));
    mgf_statusbar_message(status, s);
    snprintf(s, sizeof s, "%d%%", (int)(zoom * 100 + 0.5));
    mgf_set_text(zoomlabel, s);
}

static void scroll_to(int y)
{
    int x, old;
    mgf_scrollarea_offset(area, &x, &old);
    mgf_scrollarea_scroll_to(area, x, y < 0 ? 0 : y);
    show_state();
}

/* A place on a page into view: at the top, or if `gently`, only if it is
   not there already. */
static void go_to(int page, double y, int gently)
{
    int x, top, h = mgf_geometry(area).h;
    if (page < 0)
        return;
    mgf_layout(win);
    int at = page_rect(page).y + (int)(y * scale());
    mgf_scrollarea_offset(area, &x, &top);
    if (gently && at > top + 10 && at < top + h - 60)
        return;
    scroll_to(at - (gently ? h / 3 : GAP / 2));
}

/* ---- Zoom -------------------------------------------------------------------------------- */

/* The zoom that fits the page in view to the window. */
static double fitting(void)
{
    double w, h;
    MgfRect r = mgf_geometry(area);
    int i = shown_page >= 0 && shown_page < doc_pages(doc) ? shown_page : 0;
    doc_page_size(doc, i, &w, &h);
    double z = (r.w - 2 * GAP - mgf_text_height()) / (w * 96 / 72);     /* (less the scroll bar) */
    if (fit == FIT_PAGE && (r.h - 2 * GAP) / (h * 96 / 72) < z)
        z = (r.h - 2 * GAP) / (h * 96 / 72);
    return z;
}

static void set_zoom(double z)
{
    int x, y, w, h;
    if (!doc)
        return;
    /* What is at the window's top stays there. */
    mgf_scrollarea_offset(area, &x, &y);
    int page = page_at(y);
    page_px(page, &w, &h);
    double part = h > 0 ? (double)(y - page_rect(page).y) / h : 0;
    z = z < 0.1 ? 0.1 : z > 5 ? 5 : z;
    if (z != zoom)
        forget_pages();
    zoom = z;
    mgf_set_size_hint(view, -1, -1);    /* its size is to be asked again */
    mgf_layout(win);
    page_px(page, &w, &h);
    scroll_to(page_rect(page).y + (int)(part * h));
    mgf_update(view);
}

static void on_resized(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    if (doc && fit != FIT_NO) {
        double z = fitting();
        if (z > zoom * 1.002 || z < zoom * 0.998)
            set_zoom(z);
    }
    if (doc)
        show_state();
}

static void act_zoom(MgfWidget *w, void *data)
{
    static const double steps[] = { 0.1, 0.25, 0.5, 0.67, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2, 2.5, 3, 4, 5 };
    int by = (int)(intptr_t)data, n = (int)(sizeof steps / sizeof *steps), i = 0;
    (void)w;
    if (!doc)
        return;
    fit = FIT_NO;
    if (by > 0) {
        while (i < n - 1 && steps[i] <= zoom * 1.01)
            i++;
    } else {
        i = n - 1;
        while (i > 0 && steps[i] >= zoom * 0.99)
            i--;
    }
    set_zoom(by ? steps[i] : 1);
}

static void act_fit(MgfWidget *w, void *data)
{
    (void)w;
    fit = (int)(intptr_t)data;
    if (doc)
        set_zoom(fitting());
}

/* ---- Selecting, copying, links ------------------------------------------------------------------ */

static void act_copy(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    if (!doc || sel_from < 0 || sel_from == sel_to)
        return;
    size_t a = (size_t)(sel_from < sel_to ? sel_from : sel_to), b = (size_t)(sel_from < sel_to ? sel_to : sel_from), n = 0;
    const char *s = doc_text(doc, NULL);
    char *out = malloc(b - a + 1);
    if (!out)
        return;
    for (size_t i = a; i < b; i++) {
        if (i + 2 < b && !memcmp(s + i, "\xEF\xBF\xBC", 3)) {    /* a picture */
            i += 2;
            continue;
        }
        if (i + 1 < b && !memcmp(s + i, "\xC2\xAD", 2)) {       /* a soft hyphen */
            i++;
            continue;
        }
        out[n++] = s[i];
    }
    int cut = n > CLIP_TEXT_MAX;
    if (cut)
        for (n = CLIP_TEXT_MAX; n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80; n--)
            ;
    if (clip_set_text(out, n) == 0 && cut)
        mgf_statusbar_message(status, _("Too long for the clipboard: only the beginning was copied"));
    free(out);
}

static void act_select_all(MgfWidget *w, void *data)
{
    size_t n;
    (void)w;
    (void)data;
    if (!doc)
        return;
    doc_text(doc, &n);
    sel_from = 0;
    sel_to = (long)n;
    mgf_update(view);
}

extern char **environ;

static void follow(const char *link)
{
    char ask[700];
    if (*link == '#') {
        double y = 0;
        int p = doc_anchor(doc, link, &y);
        if (p >= 0)
            go_to(p, y, 0);
        return;
    }
    if (strncmp(link, "http://", 7) && strncmp(link, "https://", 8)) {
        snprintf(ask, sizeof ask, _("This link leads to\n%.400s\nwhich this program does not open."), link);
        mgf_message(win, "info", "ok", ask);
        return;
    }
    snprintf(ask, sizeof ask, _("Open this address in the browser?\n%.400s"), link);
    if (mgf_message(win, "info", "yesno", ask) != 0)
        return;
    pid_t pid;
    const char *app = access("/apps/netsurf", F_OK) == 0 ? "netsurf" : "links";
    char *argv[] = { "applaunch", (char *)(uintptr_t)app, (char *)(uintptr_t)link, NULL };
    if (posix_spawn(&pid, "/bin/applaunch", NULL, NULL, argv, environ) != 0)
        mgf_message(win, "error", "ok", _("The browser cannot be started."));
}

static long place_at(int x, int y, int *page, double *px, double *py)
{
    *page = page_at(y);
    MgfRect r = page_rect(*page);
    *px = (x - r.x) / scale();
    *py = (y - r.y) / scale();
    return doc_hit(doc, *page, *px, *py);
}

static int view_event(MgfWidget *w, const MgfEvent *ev)
{
    int page, x, y, h = mgf_geometry(area).h;
    double px, py;
    if (!doc)
        return 0;
    switch (ev->type) {
    case MGF_EV_PRESS:
        if (ev->button != 1)
            return 0;
        mgf_set_focus(w);
        sel_to = place_at(ev->x, ev->y, &page, &px, &py);
        if (!(ev->mods & MGF_MOD_SHIFT) || sel_from < 0)
            sel_from = sel_to;
        dragging = 1;
        moved = 0;
        mgf_update(w);
        return 1;
    case MGF_EV_MOVE:
        if (dragging) {
            long to = place_at(ev->x, ev->y, &page, &px, &py);
            /* Past the window's edge: the pages move along. */
            mgf_scrollarea_offset(area, &x, &y);
            if (ev->y < y)
                scroll_to(y - 40);
            else if (ev->y > y + h)
                scroll_to(y + 40);
            if (to != sel_to && to >= 0) {
                sel_to = to;
                moved = 1;
                mgf_update(w);
            }
        }
        return dragging;
    case MGF_EV_RELEASE:
        if (dragging && !moved) {
            place_at(ev->x, ev->y, &page, &px, &py);
            const char *link = doc_link_at(doc, page, px, py);
            dragging = 0;
            if (link)
                follow(link);
        }
        dragging = 0;
        return 1;
    case MGF_EV_WHEEL:
        if (ev->mods & MGF_MOD_CTRL) {
            act_zoom(NULL, (void *)(intptr_t)(ev->wheel > 0 ? -1 : 1));
            return 1;
        }
        return 0;                       /* the scroll area's */
    case MGF_EV_KEY:
        if (ev->pressed && ev->mods & MGF_MOD_CTRL && (ev->scancode == 0x0D || ev->scancode == 0x4E || ev->ch == '+')) {
            act_zoom(NULL, (void *)1);  /* Ctrl and =, +, or the keypad's + */
            return 1;
        }
        if (ev->pressed && ev->mods & MGF_MOD_CTRL && (ev->scancode == 0x0C || ev->scancode == 0x4A || ev->ch == '-')) {
            act_zoom(NULL, (void *)-1);
            return 1;
        }
        if (!ev->pressed || ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT))
            return 0;
        mgf_scrollarea_offset(area, &x, &y);
        if (ev->scancode == 0x39) {     /* space */
            scroll_to(ev->mods & MGF_MOD_SHIFT ? y - h * 9 / 10 : y + h * 9 / 10);
            return 1;
        }
        if (!ev->extended)
            return 0;
        switch (ev->scancode) {
        case 0x48: scroll_to(y - 48); return 1;                 /* up */
        case 0x50: scroll_to(y + 48); return 1;
        case 0x49: scroll_to(y - h * 9 / 10); return 1;         /* page up */
        case 0x51: scroll_to(y + h * 9 / 10); return 1;
        case 0x47: scroll_to(0); return 1;                      /* home */
        case 0x4F: scroll_to(1 << 30); return 1;
        case 0x4B: mgf_scrollarea_scroll_to(area, x - 48, y); return 1;
        case 0x4D: mgf_scrollarea_scroll_to(area, x + 48, y); return 1;
        }
        return 0;
    }
    return 0;
}

static void view_layout(MgfWidget *w) { (void)w; }      /* (so that the area lets it shrink) */

static const MgfClass view_class = { "docpages", 0, NULL, NULL, view_paint, view_event, view_hint, view_layout, NULL };

/* ---- Finding ----------------------------------------------------------------------------------------- */

static void find(int backward)
{
    const char *what = mgf_text(findtext);
    size_t n = 0, all;
    if (!doc || !*what)
        return;
    doc_text(doc, &all);
    long a = sel_from < sel_to ? sel_from : sel_to, b = sel_from < sel_to ? sel_to : sel_from;
    long at = doc_find(doc, what, a < 0 ? 0 : (size_t)(backward ? a : b), backward, &n);
    if (at < 0)                         /* on from the other end */
        at = doc_find(doc, what, backward ? all : 0, backward, &n);
    if (at < 0) {
        char s[300];
        snprintf(s, sizeof s, _("\"%.200s\" was not found"), what);
        mgf_statusbar_message(status, s);
        return;
    }
    sel_from = at;
    sel_to = at + (long)n;
    double y = 0;
    int page = doc_page_of(doc, (size_t)at, &y);
    go_to(page, y, 1);
    show_state();
    mgf_update(view);
}

static void act_find(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    mgf_set_visible(findbar, 1);
    mgf_set_focus(findtext);
}
static void act_find_next(MgfWidget *w, void *data)
{
    (void)w;
    if (!mgf_visible(findbar))
        act_find(NULL, NULL);
    else
        find((int)(intptr_t)data);
}
static void act_find_close(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    mgf_set_visible(findbar, 0);
    mgf_set_focus(view);
}

/* ---- The file ------------------------------------------------------------------------------------------- */

static void config_file(char *out, size_t n, int make)
{
    struct passwd *pw = getpwuid(getuid());
    const char *home = pw && pw->pw_dir ? pw->pw_dir : "/";
    snprintf(out, n, "%s/.config", home);
    if (make)
        mkdir(out, 0755);
    snprintf(out, n, "%s/.config/docview", home);
}

static void load_recent(void)
{
    char s[600];
    config_file(s, sizeof s, 0);
    FILE *f = fopen(s, "r");
    while (f && nrecent < RECENT && fgets(s, sizeof s, f)) {
        s[strcspn(s, "\n")] = '\0';
        if (*s == '/' && strlen(s) < sizeof recent[0])
            strcpy(recent[nrecent++], s);
    }
    if (f)
        fclose(f);
}

static void add_recent(const char *p)
{
    int at = 0;
    char s[600];
    while (at < nrecent && strcmp(recent[at], p))
        at++;
    if (at == nrecent)
        at = nrecent < RECENT ? nrecent++ : RECENT - 1;
    memmove(recent[1], recent[0], (size_t)at * sizeof recent[0]);
    snprintf(recent[0], sizeof recent[0], "%s", p);
    config_file(s, sizeof s, 1);
    FILE *f = fopen(s, "w");
    for (int i = 0; f && i < nrecent; i++)
        fprintf(f, "%s\n", recent[i]);
    if (f)
        fclose(f);
}

static void fill_tree(void)
{
    MgfTreeItem *at[10] = { NULL };
    DocHeading h;
    filling = 1;
    mgf_tree_clear(tree);
    for (int i = 0; doc_heading(doc, i, &h) == 0; i++) {
        int level = h.level < 0 ? 0 : h.level > 8 ? 8 : h.level, up = level;
        while (up > 0 && !at[up - 1])
            up--;
        MgfTreeItem *n = mgf_tree_add(tree, up ? at[up - 1] : NULL, *h.title ? h.title : "-");
        mgf_tree_set_data(n, (void *)(intptr_t)(i + 1));
        if (up && up < 2)
            mgf_tree_expand(tree, at[up - 1], 1);
        at[level] = n;
        for (int k = level + 1; k < 10; k++)
            at[k] = NULL;
    }
    filling = 0;
}

/* Why a file cannot be shown, in the user's language where it is one of
   these. */
static const char *reason(const char *why)
{
    static const char *const known[] = {
        /* TRANSLATORS: after "NAME cannot be opened:" */
        N_("not a DOCX or ODT document"), N_("no such file"), N_("you may not read it"), N_("it cannot be read"), N_("locked with a password"),
        N_("an old Word document (.doc) or one with a password: save it as .docx or .odt"),
        N_("an OpenDocument file, but not a text"), N_("out of memory"),
    };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!strcmp(why, known[i]))
            return _(known[i]);
    return why;
}

static int open_doc(const char *p, int quiet)
{
    char why[200], s[900], full[512];
    const char *name = strrchr(p, '/') ? strrchr(p, '/') + 1 : p;
    OfDoc *d = doc_open(p, why, sizeof why);
    if (d && doc_layout(d, fonts) != 0) {
        doc_close(d);
        d = NULL;
        snprintf(why, sizeof why, "out of memory");
    }
    if (!d) {
        snprintf(s, sizeof s, _("%.200s cannot be opened: %s"), name, reason(why));
        if (quiet)
            printf("docview: %s\n", s);
        else
            mgf_message(win, "error", "ok", s);
        return -1;
    }
    doc_close(doc);
    doc = d;
    forget_pages();
    sel_from = sel_to = -1;
    shown_page = 0;
    if (*p != '/' && getcwd(full, sizeof full - 1) && strlen(full) + strlen(p) + 2 < sizeof full) {
        strcat(full, "/");
        strcat(full, p);
        p = full;
    }
    snprintf(path, sizeof path, "%s", p);
    if (!quiet)
        add_recent(path);
    mgf_set_text(win, name);
    fill_tree();
    mgf_set_size_hint(view, -1, -1);
    mgf_layout(win);
    if (fit != FIT_NO)
        zoom = fitting();
    mgf_set_size_hint(view, -1, -1);
    mgf_layout(win);
    scroll_to(0);
    mgf_update(view);
    return 0;
}

static void act_open(MgfWidget *w, void *data)
{
    char p[512], dir[512];
    (void)w;
    (void)data;
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash)
        slash[slash == dir] = '\0';
    if (mgf_open_file(win, ".docx,.odt", *dir ? dir : NULL, p, sizeof p) == 0)
        open_doc(p, 0);
}

static void act_recent(MgfWidget *w, void *data)
{
    char p[512];
    (void)w;
    snprintf(p, sizeof p, "%s", (const char *)data);
    open_doc(p, 0);
}

static void act_export(MgfWidget *w, void *data)
{
    char p[512], s[700];
    (void)w;
    (void)data;
    snprintf(s, sizeof s - 4, "%s", path);      /* its own name, .pdf */
    char *dot = strrchr(s, '.');
    strcpy(dot && dot > strrchr(s, '/') ? dot : s + strlen(s), ".pdf");
    if (!doc || mgf_save_file(win, ".pdf", s, p, sizeof p) != 0)
        return;
    size_t n = strlen(p);
    if ((n < 4 || strcasecmp(p + n - 4, ".pdf")) && n + 5 < sizeof p) {
        strcat(p, ".pdf");              /* the dialog asked about another name */
        if (access(p, F_OK) == 0) {
            snprintf(s, sizeof s, _("%.400s is there already. Replace it?"), p);
            if (mgf_message(win, "warning", "yesno", s) != 0)
                return;
        }
    }
    if (doc_export_pdf(doc, p) != 0) {
        snprintf(s, sizeof s, _("%.400s could not be written."), p);
        mgf_message(win, "error", "ok", s);
    } else {
        snprintf(s, sizeof s, _("Saved as %.400s"), p);
        mgf_statusbar_message(status, s);
    }
}

static int draw_pages(void *data, PrintJob *j)
{
    (void)data;
    for (int i = 0; i < doc_pages(doc); i++) {
        double w, h;
        doc_page_size(doc, i, &w, &h);
        L2dCanvas *c = print_page(j, w, h);
        if (!c)
            return -1;
        doc_draw(doc, i, c);
    }
    return 0;
}

static void act_print(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    if (!doc)
        return;
    int x, y;
    mgf_scrollarea_offset(area, &x, &y);
    const char *title = doc_info(doc, "title"), *name = strrchr(path, '/');
    PrintDocument d = { .title = *title ? title : name ? name + 1 : path, .program = "LeptOS Documents", .pages = doc_pages(doc), .current = page_at(y + GAP) + 1, .draw = draw_pages };
    if (print_document(win, &d) == 1)
        mgf_statusbar_message(status, _("On its way to the printer"));
}

static void act_info(MgfWidget *w, void *data)
{
    char s[1200];
    size_t n, words = 0;
    (void)w;
    (void)data;
    if (!doc)
        return;
    const char *t = doc_text(doc, &n);
    for (size_t i = 0; i < n; i++)
        words += (unsigned char)t[i] > ' ' && (i == 0 || (unsigned char)t[i - 1] <= ' ');
    snprintf(s, sizeof s, _("Title: %.200s\nAuthor: %.200s\nFormat: %s\nPages: %d\nWords: %d"), doc_info(doc, "title"),
             doc_info(doc, "author"), doc_info(doc, "format"), doc_pages(doc), (int)words);
    mgf_message(win, "info", "ok", s);
}

static void act_go(MgfWidget *w, void *data)
{
    char s[20], ask[100];
    int by = (int)(intptr_t)data, x, y;
    (void)w;
    if (!doc)
        return;
    if (by) {
        mgf_scrollarea_offset(area, &x, &y);
        int i = page_at(y + GAP) + by;
        if (i >= 0 && i < doc_pages(doc))
            go_to(i, 0, 0);
        return;
    }
    snprintf(ask, sizeof ask, _("Go to page (1 to %d):"), doc_pages(doc));
    if (mgf_input(win, ask, "", s, sizeof s) == 0 && atoi(s) >= 1 && atoi(s) <= doc_pages(doc))
        go_to(atoi(s) - 1, 0, 0);
}

static void on_heading(MgfWidget *w, void *data)
{
    MgfTreeItem *i = mgf_tree_current(w);
    DocHeading h;
    (void)data;
    if (!filling && doc && i && doc_heading(doc, (int)(intptr_t)mgf_tree_data(i) - 1, &h) == 0)
        go_to(h.page, h.y, 0);
}

static void act_side(MgfWidget *w, void *data)
{
    int on = !mgf_visible(tree);
    (void)w;
    (void)data;
    mgf_set_visible(tree, on);
    mgf_menu_item_set_checked(item_side, on);
    mgf_layout(win);
    on_resized(NULL, NULL);
}

static void act_quit(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    mgf_quit(0);
}

/* The page number follows the scrolling, however it was done. */
static void watch(void *data)
{
    int x, y;
    (void)data;
    if (!doc)
        return;
    mgf_scrollarea_offset(area, &x, &y);
    if (page_at(y + mgf_geometry(area).h / 3) != shown_page)
        show_state();
}

/* ---- The window -------------------------------------------------------------------------------------------- */

/* A menu's item that does what a button does: act_* with its data. */
static struct action { MgfHandler fn; void *data; } actions[40];

static void menu_action(MgfMenuItem *item, void *data)
{
    struct action *a = data;
    (void)item;
    a->fn(NULL, a->data);
}

static MgfMenuItem *menu_add(MgfMenu *m, const char *text, const char *keys, MgfHandler fn, void *data)
{
    static size_t n;
    struct action *a = &actions[n < sizeof actions / sizeof *actions - 1 ? n++ : n];
    a->fn = fn;
    a->data = data;
    return mgf_menu_add(m, text, keys, menu_action, a);
}

static void build(void)
{
    MgfWidget *bar = mgf_menubar(win), *tools = mgf_toolbar(win);
    MgfMenu *m = mgf_menu_new();
    menu_add(m, _("&Open..."), "Ctrl+O", act_open, NULL);
    if (nrecent) {
        MgfMenu *r = mgf_menu_new();
        static char was[RECENT][512];
        for (int i = 0; i < nrecent; i++) {
            strcpy(was[i], recent[i]);
            menu_add(r, strrchr(was[i], '/') + 1, NULL, act_recent, was[i]);
        }
        mgf_menu_add_submenu(m, _("&Recent"), r);
    }
    menu_add(m, _("Export as &PDF..."), "Ctrl+E", act_export, NULL);
    menu_add(m, _("Prin&t..."), "Ctrl+P", act_print, NULL);
    menu_add(m, _("Propert&ies"), NULL, act_info, NULL);
    mgf_menu_add_separator(m);
    menu_add(m, _("&Quit"), "Ctrl+Q", act_quit, NULL);
    mgf_menubar_add(bar, _("&File"), m);

    m = mgf_menu_new();
    menu_add(m, _("&Copy"), "Ctrl+C", act_copy, NULL);
    menu_add(m, _("Select &All"), "Ctrl+A", act_select_all, NULL);
    mgf_menu_add_separator(m);
    menu_add(m, _("&Find..."), "Ctrl+F", act_find, NULL);
    menu_add(m, _("Find &Next"), "F3", act_find_next, (void *)0);
    menu_add(m, _("Find P&revious"), "Shift+F3", act_find_next, (void *)1);
    mgf_menubar_add(bar, _("&Edit"), m);

    m = mgf_menu_new();
    menu_add(m, _("Zoom &In"), NULL, act_zoom, (void *)1);
    menu_add(m, _("Zoom &Out"), NULL, act_zoom, (void *)-1);
    menu_add(m, _("&Actual Size"), "Ctrl+0", act_zoom, (void *)0);
    menu_add(m, _("Fit &Width"), "Ctrl+1", act_fit, (void *)FIT_WIDTH);
    menu_add(m, _("Fit &Page"), "Ctrl+2", act_fit, (void *)FIT_PAGE);
    mgf_menu_add_separator(m);
    item_side = menu_add(m, _("&Contents"), "F9", act_side, NULL);
    mgf_menu_item_set_checkable(item_side, 1);
    mgf_menu_item_set_checked(item_side, 1);
    mgf_menubar_add(bar, _("&View"), m);

    m = mgf_menu_new();
    menu_add(m, _("&Next Page"), "Ctrl+PgDn", act_go, (void *)1);
    menu_add(m, _("&Previous Page"), "Ctrl+PgUp", act_go, (void *)-1);
    menu_add(m, _("&Go to Page..."), "Ctrl+G", act_go, (void *)0);
    mgf_menubar_add(bar, _("&Go"), m);

    mgf_on(mgf_toolbar_add(tools, _("Open"), NULL, 0, 0), MGF_CLICKED, act_open, NULL);
    mgf_toolbar_add_separator(tools);
    mgf_on(mgf_toolbar_add(tools, "-", NULL, 0, 0), MGF_CLICKED, act_zoom, (void *)-1);
    mgf_on(mgf_toolbar_add(tools, "+", NULL, 0, 0), MGF_CLICKED, act_zoom, (void *)1);
    mgf_on(mgf_toolbar_add(tools, _("Width"), NULL, 0, 0), MGF_CLICKED, act_fit, (void *)FIT_WIDTH);
    mgf_on(mgf_toolbar_add(tools, _("Page"), NULL, 0, 0), MGF_CLICKED, act_fit, (void *)FIT_PAGE);
    mgf_toolbar_add_separator(tools);
    mgf_on(mgf_toolbar_add(tools, _("Find"), NULL, 0, 0), MGF_CLICKED, act_find, NULL);
    mgf_on(mgf_toolbar_add(tools, "PDF", NULL, 0, 0), MGF_CLICKED, act_export, NULL);

    MgfWidget *col = mgf_vbox(win);
    mgf_set_margins(col, 0);
    mgf_set_spacing(col, 0);
    split = mgf_splitter(col, 0);
    mgf_set_stretch(split, 1);
    tree = mgf_tree(split);
    mgf_on(tree, MGF_CHANGED, on_heading, NULL);
    area = mgf_scrollarea(split);
    view = mgf_widget_new(win, &view_class);
    mgf_set_flags(view, MGF_FOCUSABLE, 1);
    mgf_scrollarea_set_widget(area, view);
    mgf_on(area, MGF_RESIZED, on_resized, NULL);
    mgf_splitter_set_pos(split, 200);

    findbar = mgf_hbox(col);
    mgf_set_margins(findbar, 4);
    mgf_label(findbar, _("Find:"));
    findtext = mgf_lineedit(findbar, "");
    mgf_set_stretch(findtext, 1);
    mgf_on(findtext, MGF_ACTIVATED, act_find_next, (void *)0);
    mgf_on(mgf_button(findbar, _("Next")), MGF_CLICKED, act_find_next, (void *)0);
    mgf_on(mgf_button(findbar, _("Previous")), MGF_CLICKED, act_find_next, (void *)1);
    MgfWidget *done = mgf_button(findbar, _("Close"));
    mgf_on(done, MGF_CLICKED, act_find_close, NULL);
    mgf_button_set_cancel(done, 1);
    mgf_set_visible(findbar, 0);

    status = mgf_statusbar(win);
    zoomlabel = mgf_label(status, "100%");
}

/* ---- docview --test ----------------------------------------------------------------------------------------- */

static int failures;
static void check(int ok, const char *what)
{
    printf("docview: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static int test(const char *file)
{
    int w, h, stride_w, x, y;
    win = mgf_window_offscreen(900, 700);
    if (!win)
        return 1;
    build();
    mgf_layout(win);
    check(open_doc("/etc/passwd", 1) == -1 && !doc, "a file that is no document is refused");
    check(open_doc(file, 1) == 0 && doc_pages(doc) >= 2, "a document opens");
    if (!doc)
        return 1;
    mgf_repaint(win);
    const uint32_t *px = mgf_window_pixels(win, &stride_w, &h);
    MgfRect a = mgf_window_rect(area);
    int white = 0, ink = 0, gray = 0, family = 0;
    for (int i = 0; i < tl_fonts_count(fonts); i++)
        family |= !strcmp(tl_fonts_family(fonts, i), "Liberation Sans");
    check(family, "the pack's fonts are found");
    for (y = a.y; y < a.y + a.h; y++)
        for (x = a.x; x < a.x + a.w; x++) {
            uint32_t p = px[(size_t)y * (size_t)stride_w + (size_t)x] & 0xFFFFFF;
            white += p == 0xFFFFFF;
            ink += p == 0;
            gray += p == 0x808080;
        }
    check(white > a.w * a.h / 2 && ink > 200 && gray > 200, "its first page is painted");
    page_px(0, &w, &h);
    check(w > a.w * 8 / 10 && w <= a.w - 2 * GAP, "as wide as the window");
    double z = zoom;
    act_zoom(NULL, (void *)1);
    int bigger = zoom > z;
    act_zoom(NULL, (void *)0);
    check(bigger && zoom == 1, "zoom");
    act_go(NULL, (void *)1);
    mgf_scrollarea_offset(area, &x, &y);
    check(page_at(y + GAP) == 1 && shown_page == 1, "the next page");
    mgf_set_visible(findbar, 1);
    size_t n;
    const char *t = doc_text(doc, &n);
    char word[64] = "";
    /* The last word of the document, in capitals. */
    for (size_t e = n; e > 0 && !*word; e--)
        if ((t[e - 1] | 32) >= 'a' && (t[e - 1] | 32) <= 'z') {
            size_t b = e;
            while (b > 0 && (t[b - 1] | 32) >= 'a' && (t[b - 1] | 32) <= 'z' && e - b < 60)
                b--;
            for (size_t i = b; i < e; i++)
                word[i - b] = (char)(t[i] & ~32);
        }
    mgf_set_text(findtext, word);
    sel_from = sel_to = -1;
    find(1);
    check(sel_from >= 0 && (size_t)(sel_to - sel_from) == strlen(word) && !strncasecmp(t + sel_from, word, strlen(word)),
          "a word is found, from the end");
    mgf_scrollarea_offset(area, &x, &y);
    int page = doc_page_of(doc, (size_t)sel_from, NULL);
    MgfRect r = page_rect(page);
    check(y + a.h > r.y && y < r.y + r.h, "and scrolled to");
    DocHeading hd;
    check(doc_heading(doc, 0, &hd) == 0 && mgf_tree_first_child(tree, NULL) != NULL, "its headings are listed");
    fit = FIT_PAGE;
    act_fit(NULL, (void *)FIT_PAGE);
    page_px(0, &w, &h);
    check(h <= mgf_geometry(area).h, "a whole page fits");
    mgf_close(win);
    printf(failures ? "docview: %d FAILED\n" : "docview: all passed\n", failures);
    return failures != 0;
}

int main(int argc, char **argv)
{
    bindtextdomain("docview", "/apps/docview/locale");
    textdomain("docview");
    fonts = tl_fonts_system();
    if (!fonts)
        return 1;
    if (argc >= 3 && (!strcmp(argv[1], "--pdf") || !strcmp(argv[1], "--text"))) {
        char why[200];
        int pdf = !strcmp(argv[1], "--pdf");
        OfDoc *d = doc_open(argv[2], why, sizeof why);
        if (!d || doc_layout(d, fonts) != 0) {
            fprintf(stderr, "docview: %s: %s\n", argv[2], d ? "out of memory" : why);
            return 1;
        }
        if (pdf && (argc < 4 || doc_export_pdf(d, argv[3]) != 0)) {
            fprintf(stderr, "docview: %s: could not be written\n", argc < 4 ? "?" : argv[3]);
            return 1;
        }
        if (!pdf)
            fputs(doc_text(d, NULL), stdout);
        doc_close(d);
        return 0;
    }
    mgf_init(argc, argv);
    if (argc >= 3 && !strcmp(argv[1], "--test"))
        return test(argv[2]);
    load_recent();
    win = mgf_window(_("Documents"), 960, 700, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "docview: cannot open a window\n");
        return 1;
    }
    build();
    show_state();
    mgf_set_focus(view);
    mgf_timer(200, 1, watch, NULL);
    if (argc > 1)
        open_doc(argv[1], 0);
    int code = mgf_run();
    doc_close(doc);
    return code;
}
