/*
 * notifyd - the session's notification service: shows what programs ask
 * with gfx_notify as toasts in the bottom-right corner of the screen.
 *
 *   notifyd        run as part of the session (/etc/session)
 *
 * It registers as "@notify" (NOTIFY_NAME) and answers NOTIFY_SHOW calls (rat/notify.h)
 * from programs of the session's user (and root). Each notification is a
 * toast window (WIN_STYLE_TOAST: above every window, never focused, hidden
 * while the screen is locked), drawn with MGF in the user's theme and
 * font: an icon, the app's name, the title, two lines of the body. It goes
 * after its time (5 s unless asked otherwise), or at a click; the pointer
 * resting on it holds it. Up to SLOTS are on screen, stacked upwards from
 * the corner, each in the lowest free slot; the rest wait their turn.
 *
 * The loop waits for a call or a message at once (sys_accept_timeout with
 * messages too): calls are notifications, messages are the display's
 * events for the toasts, given to MGF (mgf_process).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rat.h"
#include "gfx.h"
#include "image.h"
#include "mgf.h"
#include <rat/notify.h>
#include <rat/window.h>

#define WIDTH       340
#define MARGIN      10          /* from the screen's edges */
#define GAP         8           /* between toasts */
#define PAD         8           /* inside a toast */
#define ICON        40
#define SLOTS       4
#define QUEUE_MAX   16
#define DEFAULT_MS  5000
#define MAX_MS      60000

struct toast {
    int used;
    MgfWidget *win;
    struct notify_request req;
    struct image *icon;         /* NULL: none, or it did not load */
    uint64_t until;             /* sys_clock ms when it goes; 0 while held */
    uint64_t ms;
};

static struct toast slots[SLOTS];
static struct notify_request queue[QUEUE_MAX];
static int queued;
static int height;              /* every toast's: four lines and the padding */
static uint32_t next_id = 1;

static uint64_t now_ms(void) { return (uint64_t)sys_clock() / 1000000ull; }

/* ---- Drawing ------------------------------------------------------------- */

/* Draw s from (x, y), cut with "..." to fit maxw. */
static void fit_text(MgfPainter *p, int x, int y, const char *s, int maxw, uint32_t color)
{
    if (mgf_text_width(s) <= maxw) {
        mgf_paint_text(p, x, y, s, color);
        return;
    }
    char buf[NOTIFY_BODY_MAX + 4];
    size_t n = strlen(s);
    if (n >= sizeof buf - 4) n = sizeof buf - 4;
    memcpy(buf, s, n);
    for (;;) {
        while (n > 0 && ((unsigned char)buf[n] & 0xC0) == 0x80)
            n--;                                /* to a character's start */
        memcpy(buf + n, "...", 4);
        if (n == 0 || mgf_text_width(buf) <= maxw) break;
        n--;
    }
    mgf_paint_text(p, x, y, buf, color);
}

/* The body's next line from *s, as much as fits maxw, broken at a space
   or a "\n" when it can; *s moves past it. */
static void next_line(const char **s, int maxw, char *out, size_t size)
{
    const char *p = *s;
    size_t n = 0, last_space = 0;
    while (p[n] && p[n] != '\n' && n < size - 1) {
        size_t m = n + 1;
        while (((unsigned char)p[m] & 0xC0) == 0x80) m++;   /* the whole character */
        if (m >= size) break;
        memcpy(out, p, m);
        out[m] = '\0';
        if (mgf_text_width(out) > maxw && n > 0) break;
        if (p[n] == ' ') last_space = n;
        n = m;
    }
    if (p[n] && p[n] != '\n' && last_space > 0) n = last_space;     /* a whole word */
    memcpy(out, p, n);
    out[n] = '\0';
    p += n;
    while (*p == ' ') p++;
    if (*p == '\n') p++;
    *s = p;
}

static void toast_paint(MgfWidget *w, MgfPainter *p)
{
    struct toast *t = mgf_user(w);
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p);
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_color(MGF_COLOR_BG));
    mgf_paint_frame(p, 0, 0, wd, ht, 1, mgf_color(MGF_COLOR_INK));
    mgf_paint_fill(p, 1, 1, 4, ht - 2, mgf_color(MGF_COLOR_PRIMARY));    /* a bar of colour */
    if (!t) return;
    int x = PAD + 6, lh = mgf_text_height() + 2, y = PAD;
    if (t->icon) {
        int iw = ICON, ih = ICON;               /* its shape kept, centred in the square */
        if (t->icon->width > t->icon->height) ih = ICON * t->icon->height / t->icon->width;
        else iw = ICON * t->icon->width / t->icon->height;
        mgf_paint_rgba(p, x + (ICON - iw) / 2, PAD + (ICON - ih) / 2, iw > 0 ? iw : 1, ih > 0 ? ih : 1,
                       t->icon->pixels, t->icon->width, t->icon->height);
        x += ICON + PAD;
    }
    int maxw = wd - x - PAD;
    if (t->req.app[0]) {
        fit_text(p, x, y, t->req.app, maxw, mgf_color(MGF_COLOR_DIM));
        y += lh;
    }
    fit_text(p, x, y, t->req.title, maxw, mgf_color(MGF_COLOR_TEXT));
    y += lh;
    const char *s = t->req.body;
    for (int line = 0; *s && y + lh <= ht - PAD + 2; line++) {
        char buf[NOTIFY_BODY_MAX];
        next_line(&s, maxw, buf, sizeof buf);
        int last = y + 2 * lh > ht - PAD + 2;
        if (last && *s) {                       /* more than fits: say so */
            char more[2 * NOTIFY_BODY_MAX + 2];
            snprintf(more, sizeof more, "%s %s", buf, s);
            fit_text(p, x, y, more, maxw, mgf_color(MGF_COLOR_DIM));
        } else {
            fit_text(p, x, y, buf, maxw, mgf_color(MGF_COLOR_DIM));
        }
        y += lh;
    }
}

static void close_slot(struct toast *t);

static int toast_event(MgfWidget *w, const MgfEvent *ev)
{
    struct toast *t = mgf_user(w);
    if (!t) return 0;
    if (ev->type == MGF_EV_PRESS) {             /* a click puts it away */
        close_slot(t);
        return 1;
    }
    if (ev->type == MGF_EV_ENTER) t->until = 0;                     /* held */
    if (ev->type == MGF_EV_LEAVE) t->until = now_ms() + t->ms;      /* and let go */
    return ev->type == MGF_EV_ENTER || ev->type == MGF_EV_LEAVE;
}

static const MgfClass toast_class = { "toast", 0, NULL, NULL, toast_paint, toast_event,
                                      NULL, NULL, NULL };

/* ---- Showing --------------------------------------------------------------- */

static void show(const struct notify_request *req, int slot)
{
    int sw, sh;
    if (gfx_screen_size(&sw, &sh) != 0) return;
    struct toast *t = &slots[slot];
    memset(t, 0, sizeof *t);
    t->req = *req;
    if (req->icon[0]) {
        int err = 0;
        t->icon = image_load(req->icon, &err);
        if (!t->icon)                           /* shown without it */
            fprintf(stderr, "notifyd: %s: %s\n", req->icon, image_strerror(err));
    }
    t->ms = req->ms ? (req->ms < MAX_MS ? req->ms : MAX_MS) : DEFAULT_MS;
    int x = sw - WIDTH - MARGIN;
    int y = WIN_STRIP_HEIGHT + sh - MARGIN - (slot + 1) * height - slot * GAP;
    t->win = mgf_toast(x, y, WIDTH, height);
    if (!t->win) {
        if (t->icon) image_free(t->icon);
        return;
    }
    MgfWidget *body = mgf_widget_new(t->win, &toast_class);
    mgf_set_geometry(body, 0, 0, WIDTH, height);
    mgf_set_user(body, t);
    t->until = now_ms() + t->ms;
    t->used = 1;
}

/* A free slot takes the oldest waiting notification. */
static void fill_slots(void)
{
    for (int i = 0; i < SLOTS && queued > 0; i++) {
        if (slots[i].used) continue;
        struct notify_request r = queue[0];
        memmove(queue, queue + 1, (size_t)(queued - 1) * sizeof queue[0]);
        queued--;
        show(&r, i);
    }
}

static void close_slot(struct toast *t)
{
    if (!t->used) return;
    t->used = 0;
    MgfWidget *win = t->win;
    t->win = NULL;
    if (win) {
        for (MgfWidget *c = mgf_first_child(win); c; c = mgf_next_sibling(c))
            mgf_set_user(c, NULL);              /* paints nothing of it now */
        mgf_close(win);
    }
    if (t->icon) image_free(t->icon);
    t->icon = NULL;
}

static int showing(void)
{
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].used) return 1;
    return 0;
}

/* ms until the next toast goes; 0: none is due to go (wait for ever). */
static uint64_t next_timeout(void)
{
    uint64_t now = now_ms(), best = 0;
    for (int i = 0; i < SLOTS; i++) {
        if (!slots[i].used || !slots[i].until) continue;
        uint64_t left = slots[i].until > now ? slots[i].until - now : 1;
        if (!best || left < best) best = left;
    }
    return best;
}

static void expire(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].used && slots[i].until && slots[i].until <= now)
            close_slot(&slots[i]);
}

/* ---- The service ------------------------------------------------------------ */

static int terminated(const char *s, size_t size) { return memchr(s, '\0', size) != NULL; }

static void handle_call(int64_t client, const struct notify_request *req, uint64_t len,
                        uint32_t uid, uint32_t me)
{
    struct notify_reply rep = { .status = 0 };
    if (len != sizeof *req || req->op != NOTIFY_SHOW ||
        !terminated(req->app, sizeof req->app) || !terminated(req->title, sizeof req->title) ||
        !terminated(req->body, sizeof req->body) || !terminated(req->icon, sizeof req->icon)) {
        rep.status = RAT_EINVAL;
    } else if (uid != me && uid != 0) {
        rep.status = RAT_EPERM;                 /* not this session's */
    } else {
        rep.id = next_id++;
        if (queued < QUEUE_MAX)
            queue[queued++] = *req;             /* else: too many at once, dropped */
    }
    sys_reply((uint64_t)client, &rep, sizeof rep);
}

int main(void)
{
    int64_t r = sys_register(NOTIFY_NAME);
    if (r < 0) {
        fprintf(stderr, "notifyd: cannot register \"%s\": %s\n", NOTIFY_NAME,
                r == RAT_EEXIST ? "already running" : "refused");
        return 1;
    }
    char *argv[] = { "notifyd", NULL };
    mgf_init(1, argv);
    height = 2 * PAD + 4 * (mgf_text_height() + 2);
    if (height < 2 * PAD + ICON) height = 2 * PAD + ICON;
    uint32_t me, my_gid;
    sys_getcred(&me, &my_gid);

    for (;;) {
        struct notify_request req;
        uint64_t len = 0;
        uint32_t uid = 0, gid = 0;
        int64_t client = sys_accept_timeout(&req, sizeof req, &len, 1, &uid, &gid,
                                            next_timeout());
        if (client >= 0) {
            handle_call(client, &req, len, uid, me);
        } else if (client == RAT_EMSG) {
            if (showing()) {
                mgf_process(0);                 /* a toast's event */
            } else {
                struct rat_message m;           /* one for a toast gone: dropped */
                sys_receive_poll(&m);
            }
        }
        expire();
        fill_slots();
        if (showing())
            mgf_process(0);                     /* paint what changed */
    }
}
