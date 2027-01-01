/*
 * view.c - a message shown: liboffice sets its HTML (or its plain text,
 * made HTML first) on one long page as wide as the window.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app.h"
#include "clip.h"
#include "doc.h"
#include "gfx.h"
#include "httpc.h"

#define MARGIN  400                     /* pixels drawn beyond what is seen */
#define PAGES   64
#define MOST_PICTURES 80
#define PICTURE_SIZE  (6 << 20)

MgfWidget *view_area, *view_page;
void (*view_link)(const char *);
void (*view_hover)(const char *);
void (*view_menu)(int x, int y, const char *link);

static MailMsg *msg;
static OfDoc *doc;
static TlFonts *fonts;
static char *html;                      /* what doc is of */
static char note[300];
static double zoom = 1;
static int plain, laid_width, high;     /* pixels */
static int tops[PAGES + 1];
static long sel_from = -1, sel_to = -1;
static int dragging, moved;
static L2dSurface *strip;               /* what was drawn: from strip_y on */
static int strip_y;
static const char *hovered;

static double scale(void) { return zoom * 96 / 72; }

/* ---- Pictures on the net: only when asked for ---------------------------------------- */

struct picture { char *address; char *data; size_t n; };
static struct picture *pictures;        /* those that came, for this message */
static int npictures;
static char *wanted[MOST_PICTURES];
static int nwanted;
static int fetching;                    /* the number of the fetch; a former one's pictures are dropped */

struct fetch { int serial, n, came; struct picture p[MOST_PICTURES]; };
static struct fetch *fetched;
static pthread_mutex_t fetched_lock = PTHREAD_MUTEX_INITIALIZER;

static int picture_body(void *ctx, const void *data, size_t len)
{
    struct picture *p = ctx;
    if (p->n + len > PICTURE_SIZE)
        return 1;
    char *t = realloc(p->data, p->n + len);
    if (!t)
        return 1;
    memcpy(t + p->n, data, len);
    p->data = t;
    p->n += len;
    return 0;
}

static void fetch_free(struct fetch *f)
{
    for (int i = 0; f && i < f->n; i++) {
        free(f->p[i].address);
        free(f->p[i].data);
    }
    free(f);
}

static void *fetch_all(void *arg)
{
    struct fetch *f = arg;
    char err[128];
    for (int i = 0; i < f->n; i++) {
        struct http_request rq = { .url = f->p[i].address, .follow = 1, .timeout_s = 15, .user_agent = "Mail" };
        struct http_response rs;
        struct http_callbacks cb = { .ctx = &f->p[i], .body = picture_body };
        if (http_fetch(&rq, &rs, &cb, err, sizeof err) != HTTP_OK || rs.status != 200) {
            free(f->p[i].data);
            f->p[i].data = NULL;
            f->p[i].n = 0;
        }
        f->came += f->p[i].data != NULL;
    }
    struct answer *a = calloc(1, sizeof *a);
    pthread_mutex_lock(&fetched_lock);
    fetch_free(fetched);
    fetched = f;
    pthread_mutex_unlock(&fetched_lock);
    if (a) {
        a->what = A_PICTURES;
        answer_put(a);
    }
    return NULL;
}

void view_fetch_pictures(void)
{
    struct fetch *f = nwanted ? calloc(1, sizeof *f) : NULL;
    pthread_t t;
    pthread_attr_t attr;
    if (!f)
        return;
    f->serial = ++fetching;
    for (int i = 0; i < nwanted; i++)
        if ((f->p[f->n].address = strdup(wanted[i])) != NULL) f->n++;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &attr, fetch_all, f) != 0) fetch_free(f);
    else say("%s", _("Getting the pictures..."));
    pthread_attr_destroy(&attr);
}

static void forget_pictures(void)
{
    for (int i = 0; i < npictures; i++) {
        free(pictures[i].address);
        free(pictures[i].data);
    }
    free(pictures);
    pictures = NULL;
    npictures = 0;
    for (int i = 0; i < nwanted; i++) free(wanted[i]);
    nwanted = 0;
}

/* What the HTML reader asks for: a part of the message, or a picture that came. */
static void *get_picture(void *data, const char *address, size_t *n)
{
    (void)data;
    if (!strncasecmp(address, "cid:", 4)) {
        MailPart p;
        for (int i = 0; msg && mail_part(msg, i, &p) == 0; i++)
            if (*p.id && !strcmp(p.id, address + 4))
                return mail_part_data(msg, i, n);
        return NULL;
    }
    if (strncasecmp(address, "http://", 7) && strncasecmp(address, "https://", 8))
        return NULL;
    for (int i = 0; i < npictures; i++)
        if (!strcmp(pictures[i].address, address)) {
            char *copy = pictures[i].data ? malloc(pictures[i].n) : NULL;
            if (copy) memcpy(copy, pictures[i].data, *n = pictures[i].n);
            return copy;
        }
    for (int i = 0; i < nwanted; i++)
        if (!strcmp(wanted[i], address))
            return NULL;
    if (nwanted < MOST_PICTURES && (wanted[nwanted] = strdup(address)) != NULL) nwanted++;
    return NULL;
}

int view_remote(void) { return doc ? doc_remote(doc) : 0; }

/* ---- Plain text as HTML ------------------------------------------------------------------- */

struct out { char *s; size_t n, cap; };
static void put(struct out *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        size_t cap = (o->cap ? o->cap * 2 : 4096) + n;
        char *t = realloc(o->s, cap);
        if (!t)
            return;
        o->s = t;
        o->cap = cap;
    }
    memcpy(o->s + o->n, s, n);
    o->n += n;
    o->s[o->n] = '\0';
}
static void puts_(struct out *o, const char *s) { put(o, s, strlen(s)); }

static void put_escaped(struct out *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '<') puts_(o, "&lt;");
        else if (s[i] == '>') puts_(o, "&gt;");
        else if (s[i] == '&') puts_(o, "&amp;");
        else if (s[i] == '"') puts_(o, "&quot;");
        else if (s[i] == ' ' && (i == 0 || s[i - 1] == ' ')) puts_(o, "&nbsp;");      /* spaces that set things in columns */
        else if (s[i] == '\t') puts_(o, "&nbsp;&nbsp;&nbsp; ");
        else put(o, s + i, 1);
    }
}

/* An address beginning at s: how long, 0: none. */
static size_t address_at(const char *s, size_t n, int *mail)
{
    size_t k = 0;
    *mail = 0;
    if ((n > 8 && !strncasecmp(s, "https://", 8)) || (n > 7 && !strncasecmp(s, "http://", 7))) {
        while (k < n && (unsigned char)s[k] > 32 && !strchr("<>\"", s[k])) k++;
        int open = 0;
        for (size_t i = 0; i < k; i++) open += (s[i] == '(') - (s[i] == ')');
        while (k && (strchr(".,;:!?'*", s[k - 1]) || (s[k - 1] == ')' && open < 0))) open += s[--k] == ')';
        return k > 8 ? k : 0;
    }
    while (k < n && (isalnum((unsigned char)s[k]) || strchr("._+-", s[k]))) k++;
    if (!k || k >= n || s[k] != '@')
        return 0;
    size_t at = k++, dots = 0;
    while (k < n && (isalnum((unsigned char)s[k]) || s[k] == '-' || (s[k] == '.' && k + 1 < n && isalnum((unsigned char)s[k + 1])))) dots += s[k++] == '.';
    *mail = 1;
    return dots && k > at + 3 ? k : 0;
}

static void put_line(struct out *o, const char *s, size_t n)
{
    size_t from = 0;
    for (size_t i = 0; i < n;) {
        int mail, begins = i == 0 || !(isalnum((unsigned char)s[i - 1]) || strchr("._+-/", s[i - 1]));
        size_t k = begins ? address_at(s + i, n - i, &mail) : 0;
        if (!k) {
            i++;
            continue;
        }
        put_escaped(o, s + from, i - from);
        puts_(o, mail ? "<a href=\"mailto:" : "<a href=\"");
        put_escaped(o, s + i, k);
        puts_(o, "\">");
        put_escaped(o, s + i, k);
        puts_(o, "</a>");
        i += k;
        from = i;
    }
    put_escaped(o, s + from, n - from);
}

static char *text_html(const char *s)
{
    struct out o = { 0 };
    int depth = 0;
    puts_(&o, "<body>");
    while (*s) {
        size_t n = strcspn(s, "\n");
        const char *l = s, *e = s + n;
        int d = 0;
        while (l < e && *l == '>' && d < 20) {
            d++;
            l++;
            if (l < e && *l == ' ') l++;
        }
        for (; depth < d; depth++) puts_(&o, "<blockquote type=cite>");
        for (; depth > d; depth--) puts_(&o, "</blockquote>");
        if (e > l && e[-1] == '\r') e--;
        put_line(&o, l, (size_t)(e - l));
        puts_(&o, "<br>");
        s += n + (s[n] == '\n');
    }
    for (; depth > 0; depth--) puts_(&o, "</blockquote>");
    return o.s;
}

/* ---- Setting it ------------------------------------------------------------------------------- */

static void forget(void)
{
    doc_close(doc);
    doc = NULL;
    l2d_surface_free(strip);
    strip = NULL;
    hovered = NULL;
}

static void set(void)
{
    int w = mgf_geometry(view_area).w - mgf_text_height() - 8;     /* (less the scroll bar) */
    if (w < 80) w = 80;
    forget();
    laid_width = w;
    high = 0;
    for (int i = 0; i < nwanted; i++) free(wanted[i]);
    nwanted = 0;
    if (html) {
        doc = doc_from_html(html, strlen(html), w / scale(), get_picture, NULL);
        if (doc && doc_layout(doc, fonts) != 0) forget();
        int n = doc ? doc_pages(doc) : 0;
        for (int i = 0; i < n && i < PAGES; i++) {
            tops[i] = high;
            high += (int)((doc_page_used(doc, i) + 9) * scale()) + 1;
        }
    }
    mgf_set_size_hint(view_page, -1, -1);
    mgf_layout(mgf_window_of(view_area));
    mgf_update(view_page);
}

static void set_html(void)
{
    int body = msg ? mail_body(msg, !plain) : -1;
    free(html);
    html = NULL;
    sel_from = sel_to = -1;
    if (body < 0) {
        if (msg) html = strdup(_("<i>There is no text in this message.</i>"));
        return;
    }
    MailPart p;
    char *t = mail_part_text(msg, body);
    mail_part(msg, body, &p);
    if (t && !strcmp(p.type, "text/html") && !plain) {
        html = t;
        return;
    }
    if (t && !strcmp(p.type, "text/html")) {
        char *u = mail_html_text(t);
        free(t);
        t = u;
    }
    html = t ? text_html(t) : NULL;
    free(t);
}

static void to_top(void) { mgf_scrollarea_scroll_to(view_area, 0, 0); }

void view_message(MailMsg *m)
{
    mail_free(msg);
    msg = m;
    note[0] = '\0';
    fetching++;
    forget_pictures();
    set_html();
    set();
    to_top();
}

void view_say(const char *text)
{
    view_message(NULL);
    snprintf(note, sizeof note, "%s", text);
    mgf_update(view_page);
}

MailMsg *view_current(void) { return msg; }

void view_set_plain(int on)
{
    plain = on;
    set_html();
    set();
    to_top();
}

void view_zoom(int by)
{
    static const double steps[] = { 0.5, 0.67, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2, 2.5, 3 };
    int n = (int)(sizeof steps / sizeof *steps), i = 0;
    while (i < n - 1 && steps[i] < zoom - 0.01) i++;
    i += by;
    zoom = by == 0 ? 1 : steps[i < 0 ? 0 : i >= n ? n - 1 : i];
    set();
}

void view_pictures_came(void)
{
    pthread_mutex_lock(&fetched_lock);
    struct fetch *f = fetched;
    fetched = NULL;
    pthread_mutex_unlock(&fetched_lock);
    if (!f)
        return;
    if (f->serial == fetching && msg) {
        struct picture *p = realloc(pictures, (size_t)(npictures + f->n) * sizeof *p);
        if (p) {
            pictures = p;
            for (int i = 0; i < f->n; i++) {
                pictures[npictures++] = f->p[i];
                f->p[i] = (struct picture){ 0 };
            }
        }
        set();
        if (f->came < f->n) say(ngettext("%d picture did not come", "%d pictures did not come", (unsigned)(f->n - f->came)), f->n - f->came);
        else say("%s", "");
    }
    fetch_free(f);
}

/* ---- The page ----------------------------------------------------------------------------------------- */

static int page_at(int y)
{
    int n = doc ? doc_pages(doc) : 0, i = 0;
    if (n > PAGES) n = PAGES;
    while (i + 1 < n && y >= tops[i + 1]) i++;
    return i;
}

static void hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 80;
    *height = high;
}

static void draw_strip(int y, int h)
{
    int w = mgf_geometry(view_page).w;
    if (strip && strip->width == w && y >= strip_y && y + h <= strip_y + strip->height)
        return;
    l2d_surface_free(strip);
    strip_y = y - MARGIN < 0 ? 0 : y - MARGIN;
    strip = l2d_surface_new(w, h + 2 * MARGIN);
    L2dCanvas *c = strip ? l2d_canvas_new(strip) : NULL;
    if (!c) {
        l2d_surface_free(strip);
        strip = NULL;
        return;
    }
    l2d_fill_rect(c, 0, 0, w, strip->height, 0xFFFFFFFF);
    int n = doc_pages(doc);
    for (int i = page_at(strip_y); i < n && i < PAGES && tops[i] < strip_y + strip->height; i++) {
        l2d_save(c);
        l2d_translate(c, 0, tops[i] - strip_y);
        l2d_scale(c, scale(), scale());
        doc_draw_part(doc, i, c, (strip_y - tops[i]) / scale(), (strip_y + strip->height - tops[i]) / scale());
        l2d_restore(c);
    }
    l2d_canvas_free(c);
}

struct marking { struct gfx_window *g; int x, y; uint32_t color; };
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
            for (int s = 0; s < 24; s += 8) out |= (p[u] >> s & 255) * ((m->color >> s & 255) / 2 + 127) / 255 << s;
            p[u] = out;
        }
    }
}

static void paint(MgfWidget *w, MgfPainter *p)
{
    struct gfx_window scratch, *g;
    int dx, dy, W = mgf_paint_width(p), H = mgf_paint_height(p);
    (void)w;
    mgf_paint_fill(p, 0, 0, W, H, doc ? 0xFFFFFF : mgf_color(MGF_COLOR_FIELD));
    if (!doc) {
        if (*note) mgf_paint_text(p, (W - mgf_text_width(note)) / 2, 40, note, mgf_color(MGF_COLOR_INK));
        return;
    }
    if (!(g = mgf_paint_gfx_begin(p, &scratch, &dx, &dy)))
        return;
    int gw = (int)g->width, gh = (int)g->height;
    draw_strip(-dy < 0 ? 0 : -dy, gh);
    for (int v = 0; strip && v < gh; v++) {
        int y = v - dy - strip_y, x0 = dx < 0 ? 0 : dx, x1 = dx + strip->width > gw ? gw : dx + strip->width;
        if (y >= 0 && y < strip->height && x1 > x0)
            memcpy(g->pixels + (size_t)v * g->width + x0, strip->pixels + (size_t)y * (size_t)strip->stride + (x0 - dx), (size_t)(x1 - x0) * 4);
    }
    size_t a = (size_t)(sel_from < sel_to ? sel_from : sel_to), b = (size_t)(sel_from < sel_to ? sel_to : sel_from);
    if (sel_from >= 0 && a != b)
        for (int i = page_at(-dy); i < doc_pages(doc) && i < PAGES && tops[i] + dy < gh; i++) {
            struct marking m = { g, dx, tops[i] + dy, mgf_color(MGF_COLOR_SEL) };
            doc_boxes(doc, i, a, b, mark, &m);
        }
    mgf_paint_gfx_end(p);
}

static void scroll_to(int y) { mgf_scrollarea_scroll_to(view_area, 0, y < 0 ? 0 : y); }

static long place_at(int x, int y, const char **link)
{
    int i = page_at(y);
    double px = x / scale(), py = (y - tops[i]) / scale();
    if (link) *link = doc_link_at(doc, i, px, py);
    return doc_hit(doc, i, px, py);
}

static void hover(const char *link)
{
    if (link == hovered)
        return;
    hovered = link;
    if (view_hover) view_hover(link);
}

static int event(MgfWidget *w, const MgfEvent *ev)
{
    int x, y, h = mgf_geometry(view_area).h;
    const char *link = NULL;
    if (!doc)
        return 0;
    mgf_scrollarea_offset(view_area, &x, &y);
    switch (ev->type) {
    case MGF_EV_PRESS:
        mgf_set_focus(w);
        if (ev->button == 3)
            return 0;
        if (ev->button == 2) {
            place_at(ev->x, ev->y, &link);
            if (view_menu) view_menu(ev->x, ev->y, link);
            return 1;
        }
        sel_to = place_at(ev->x, ev->y, NULL);
        if (!(ev->mods & MGF_MOD_SHIFT) || sel_from < 0) sel_from = sel_to;
        dragging = 1;
        moved = 0;
        mgf_update(w);
        return 1;
    case MGF_EV_MOVE: {
        long to = place_at(ev->x, ev->y, &link);
        if (!dragging) {
            hover(link);
            return 0;
        }
        if (ev->y < y) scroll_to(y - 40);
        else if (ev->y > y + h) scroll_to(y + 40);
        if (to != sel_to && to >= 0) {
            sel_to = to;
            moved = 1;
            mgf_update(w);
        }
        return 1;
    }
    case MGF_EV_LEAVE:
        hover(NULL);
        return 0;
    case MGF_EV_RELEASE:
        if (dragging && !moved && ev->button == 1) {
            dragging = 0;
            place_at(ev->x, ev->y, &link);
            if (link && view_link) {
                char *copy = strdup(link);      /* (the message may change meanwhile) */
                if (copy) view_link(copy);
                free(copy);
            }
        }
        dragging = 0;
        return 1;
    case MGF_EV_WHEEL:
        if (!(ev->mods & MGF_MOD_CTRL))
            return 0;
        view_zoom(ev->wheel > 0 ? -1 : 1);
        return 1;
    case MGF_EV_KEY:
        if (ev->pressed && ev->mods & MGF_MOD_CTRL && (ev->scancode == 0x0D || ev->scancode == 0x4E || ev->ch == '+')) {
            view_zoom(1);               /* Ctrl and =, +, or the keypad's + */
            return 1;
        }
        if (ev->pressed && ev->mods & MGF_MOD_CTRL && (ev->scancode == 0x0C || ev->scancode == 0x4A || ev->ch == '-')) {
            view_zoom(-1);
            return 1;
        }
        if (!ev->pressed || ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT))
            return 0;
        if (ev->scancode == 0x39) {
            scroll_to(ev->mods & MGF_MOD_SHIFT ? y - h * 9 / 10 : y + h * 9 / 10);
            return 1;
        }
        if (!ev->extended)
            return 0;
        switch (ev->scancode) {
        case 0x48: scroll_to(y - 48); return 1;
        case 0x50: scroll_to(y + 48); return 1;
        case 0x49: scroll_to(y - h * 9 / 10); return 1;
        case 0x51: scroll_to(y + h * 9 / 10); return 1;
        case 0x47: scroll_to(0); return 1;
        case 0x4F: scroll_to(1 << 30); return 1;
        }
    }
    return 0;
}

void view_page_down(void)
{
    int x, y;
    mgf_scrollarea_offset(view_area, &x, &y);
    scroll_to(y + mgf_geometry(view_area).h * 9 / 10);
}
int view_at_end(void)
{
    int x, y;
    mgf_scrollarea_offset(view_area, &x, &y);
    return y + mgf_geometry(view_area).h >= high;
}

/* ---- Selecting, finding ------------------------------------------------------------------------------------- */

void view_copy(void)
{
    if (!doc || sel_from < 0 || sel_from == sel_to)
        return;
    size_t a = (size_t)(sel_from < sel_to ? sel_from : sel_to), b = (size_t)(sel_from < sel_to ? sel_to : sel_from), n = 0;
    const char *s = doc_text(doc, NULL);
    char *out = malloc(b - a + 1);
    if (!out)
        return;
    for (size_t i = a; i < b; i++) {
        if (i + 2 < b && !memcmp(s + i, "\xEF\xBF\xBC", 3)) {   /* a picture */
            i += 2;
            continue;
        }
        if (i + 1 < b && !memcmp(s + i, "\xC2\xA0", 2)) {
            out[n++] = ' ';
            i++;
            continue;
        }
        out[n++] = s[i];
    }
    int cut = n > CLIP_TEXT_MAX;
    if (cut)
        for (n = CLIP_TEXT_MAX; n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80; n--)
            ;
    if (clip_set_text(out, n) == 0 && cut) say("%s", _("Too long for the clipboard: only the beginning was copied"));
    free(out);
}

void view_select_all(void)
{
    size_t n;
    if (!doc)
        return;
    doc_text(doc, &n);
    sel_from = 0;
    sel_to = (long)n;
    mgf_update(view_page);
}

void view_find(const char *text)
{
    size_t n = 0;
    if (!doc || !*text)
        return;
    long from = sel_from > sel_to ? sel_from : sel_to, at = doc_find(doc, text, from < 0 ? 0 : (size_t)from, 0, &n);
    if (at < 0) at = doc_find(doc, text, 0, 0, &n);
    if (at < 0) {
        say(_("\"%.100s\" was not found"), text);
        return;
    }
    sel_from = at;
    sel_to = at + (long)n;
    double y = 0;
    int page = doc_page_of(doc, (size_t)at, &y), x, top, h = mgf_geometry(view_area).h;
    if (page < 0 || page >= PAGES)
        return;
    int to = tops[page] + (int)(y * scale());
    mgf_scrollarea_offset(view_area, &x, &top);
    if (to < top + 10 || to > top + h - 40) scroll_to(to - h / 3);
    mgf_update(view_page);
}

static void on_resized(MgfWidget *w, void *data)
{
    (void)data;
    if (html && mgf_geometry(w).w - mgf_text_height() - 8 != laid_width) set();
}

static void lay(MgfWidget *w) { (void)w; }      /* (so that the area lets it shrink) */
static const MgfClass page_class = { "mailpage", 0, NULL, NULL, paint, event, hint, lay, NULL };

MgfWidget *view_new(MgfWidget *parent)
{
    if (!fonts) fonts = tl_fonts_system();
    view_area = mgf_scrollarea(parent);
    view_page = mgf_widget_new(view_area, &page_class);
    mgf_set_flags(view_page, MGF_FOCUSABLE, 1);
    mgf_scrollarea_set_widget(view_area, view_page);
    mgf_on(view_area, MGF_RESIZED, on_resized, NULL);
    return view_area;
}
