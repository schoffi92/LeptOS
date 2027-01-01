/*
 * volumemixerdlg - the volume mixer: the master volume and one volume for
 * each app that plays sound.
 *
 *   volumemixerdlg
 *
 * The tray's volume popup starts it (Mixer...); it can also be run from the
 * Terminal. An "app" is a stream name (see <rat/audio.h>): Doom has two,
 * doom (effects) and doom-music. Every row has a slider, a mute button, the
 * volume in per cent and a level meter. An app that is not playing now but
 * has a volume of its own stays in the list, dimmed, so it can be set before
 * it starts.
 *
 * A change is heard at once (audiod) and saved at once (volumes.h), so there
 * is no OK button. Keys: Up/Down pick a row, Left/Right change it by 5%,
 * Home/End 0% and 100%, M mutes, Esc closes.
 */

#include "rat.h"
#include "gfx.h"
#include "audio.h"
#include "volumes.h"
#include "uifont.h"
#include "uitheme.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define WIDTH     460
#define ROW_H     34
#define VISIBLE   8                     /* app rows shown; more scroll */
#define TOP       8                     /* the master row */
#define APPS_Y    (TOP + ROW_H + 9)     /* below the master row and a rule */
#define HINT_H    26
#define HEIGHT    (APPS_Y + VISIBLE * ROW_H + HINT_H)

#define NAME_X    14
#define TRACK_X   150
#define TRACK_W   180
#define PCT_X     (TRACK_X + TRACK_W + 16)
#define MUTE_W    62
#define MUTE_H    22
#define MUTE_X    (WIDTH - MUTE_W - 12)

struct row {
    char     name[AUDIO_NAME_MAX];      /* "" = the master */
    uint32_t volume;
    uint32_t unmute;                    /* what mute took away (0: unity) */
    int      playing;
    int      level;                     /* meter, 0..TRACK_W, falls slowly */
};

static struct gfx_window win;
static struct gfx_font uifont;
static struct ui_theme T;
static int have_audio;

static struct row master_row;
static struct row apps[AUDIO_LIST_MAX];
static int app_count;
static int sel;                         /* 0 = master, 1.. = apps[sel - 1] */
static int top;                         /* first app row shown */
static int dragging = -1;               /* the row whose slider follows the mouse */

static uint32_t percent(uint32_t v) { return (v * 100 + AUDIO_VOLUME_UNITY / 2) / AUDIO_VOLUME_UNITY; }

static struct row *row_at(int i) { return i == 0 ? &master_row : &apps[i - 1]; }

/* One 5% step up (+1) or down (-1) from v, landing on a whole 5%. */
static int step(uint32_t v, int dir)
{
    int p = (int)percent(v);
    p = dir > 0 ? (p / 5 + 1) * 5 : ((p + 4) / 5 - 1) * 5;
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    return (p * AUDIO_VOLUME_UNITY + 50) / 100;
}

/* Letters compared without case, for a stable alphabetical list. */
static int name_cmp(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a;
        int y = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b;
        if (x != y || !x)
            return x - y;
    }
}

/* ---- The meter ----------------------------------------------------------- */

/* A peak (0..32767) as a meter length, on a decibel scale from -60 dB (0)
   to 0 dB (TRACK_W): log2 from the top bit and the next four, so no libm.
   One bit is 6.02 dB, so 60 dB is about 10 bits under full scale. */
static int meter_len(uint32_t peak)
{
    if (peak == 0)
        return 0;
    int msb = 31 - __builtin_clz(peak);
    int frac = msb >= 4 ? (int)((peak >> (msb - 4)) & 15) : (int)((peak << (4 - msb)) & 15);
    int log16 = msb * 16 + frac;                /* log2(peak) in sixteenths */
    int below = 15 * 16 - log16;                /* sixteenths of a bit under 32768 */
    int len = TRACK_W - below * TRACK_W / (10 * 16);
    return len < 0 ? 0 : len > TRACK_W ? TRACK_W : len;
}

/* ---- What audiod says ---------------------------------------------------- */

static int protected = 1;               /* the speaker protection is on */

/* Read the list again: volumes, who plays, the peaks. Keeps each name's
   unmute value and meter, and the selection on the same name. */
static void refresh(void)
{
    static struct audio_list list;
    if (audio_list_apps(&list) != 0) {
        have_audio = 0;
        return;
    }
    have_audio = 1;
    struct audio_info info;
    protected = audio_peek_info(&info) != 0 || info.protection;

    char selname[AUDIO_NAME_MAX];
    rat_snprintf(selname, sizeof selname, "%s", sel > 0 && sel <= app_count ? apps[sel - 1].name : "");

    static struct row old[AUDIO_LIST_MAX];
    int old_count = app_count;
    memcpy(old, apps, sizeof(struct row) * (size_t)app_count);

    master_row.volume = list.master_volume;
    uint32_t loudest = 0;
    app_count = 0;
    for (uint32_t i = 0; i < list.count && app_count < AUDIO_LIST_MAX; i++) {
        const struct audio_app *a = &list.app[i];
        struct row r;
        memset(&r, 0, sizeof r);
        rat_snprintf(r.name, sizeof r.name, "%s", a->name);
        r.volume = a->volume;
        r.playing = a->streams > 0;
        for (int k = 0; k < old_count; k++)
            if (!strcmp(old[k].name, r.name)) {
                r.unmute = old[k].unmute;
                r.level = old[k].level;
            }
        int len = meter_len(a->peak);
        r.level = len > r.level ? len : r.level * 3 / 4;   /* rise at once, fall slowly */
        if (a->peak > loudest)
            loudest = a->peak;
        /* Insert in alphabetical order. */
        int at = app_count;
        while (at > 0 && name_cmp(apps[at - 1].name, r.name) > 0) {
            apps[at] = apps[at - 1];
            at--;
        }
        apps[at] = r;
        app_count++;
    }
    int len = meter_len(loudest);
    master_row.level = len > master_row.level ? len : master_row.level * 3 / 4;

    if (selname[0]) {
        for (int k = 0; k < app_count; k++)
            if (!strcmp(apps[k].name, selname))
                sel = k + 1;
    }
    if (sel > app_count)
        sel = app_count;
}

/* ---- Changing a volume ------------------------------------------------------ */

/* Set row i's volume in audiod and in the saved file. `save` is 0 while the
   mouse drags (saved once, on release). */
static void set_row(int i, int v, int save)
{
    struct row *r = row_at(i);
    if (v < 0) v = 0;
    if (v > AUDIO_VOLUME_UNITY) v = AUDIO_VOLUME_UNITY;
    int rc = i == 0 ? audio_set_master((uint32_t)v) : audio_set_app_volume(r->name, (uint32_t)v);
    if (rc != 0)
        return;
    r->volume = (uint32_t)v;
    if (save)
        i == 0 ? volumes_save_master(r->volume) : volumes_save_app(r->name, r->volume);
}

static void toggle_mute(int i)
{
    struct row *r = row_at(i);
    if (r->volume > 0) {
        r->unmute = r->volume;
        set_row(i, 0, 1);
    } else {
        set_row(i, r->unmute ? (int)r->unmute : AUDIO_VOLUME_UNITY, 1);
    }
}

/* ---- Drawing --------------------------------------------------------------- */

static int row_y(int i)                 /* -1: scrolled out of sight */
{
    if (i == 0)
        return TOP;
    int k = i - 1 - top;
    return k >= 0 && k < VISIBLE ? APPS_Y + k * ROW_H : -1;
}

static void draw_row(int i, int y)
{
    const struct row *r = row_at(i);
    int sc = gfx_font_scale(&win);
    int fh = (win.font ? win.font->height : 8) * sc;
    int selected = i == sel;
    uint32_t text = (i == 0 || r->playing) ? T.text : T.dim;
    if (selected)                       /* a frame: a filled row would hide the slider */
        ui_outline(&win, 4, y, WIDTH - 8, ROW_H - 2, 2, T.sel);

    /* The name, cut to fit before the slider. */
    char name[AUDIO_NAME_MAX + 2];
    rat_snprintf(name, sizeof name, "%s", i == 0 ? _("Master") : r->name);
    for (size_t n = strlen(name); n > 1 && gfx_text_width(&win, name, sc) > TRACK_X - NAME_X - 8; n--)
        name[n - 1] = 0;
    gfx_text(&win, NAME_X, y + (ROW_H - 2 - fh) / 2, name, text, sc);

    /* The slider: the track, filled up to the volume, and a knob; under it
       the meter. */
    int ty = y + ROW_H / 2 - 6;
    int fill = (int)(r->volume * TRACK_W / AUDIO_VOLUME_UNITY);
    gfx_fill(&win, TRACK_X, ty, TRACK_W, 6, T.sb_track);
    gfx_fill(&win, TRACK_X, ty, fill, 6, r->volume ? T.primary : T.dim);
    gfx_fill(&win, TRACK_X + fill - 3, ty - 4, 7, 14, T.ink);
    gfx_fill(&win, TRACK_X, ty + 10, TRACK_W, 3, T.sb_track);
    if (r->level)
        gfx_fill(&win, TRACK_X, ty + 10, r->level, 3, r->level > TRACK_W * 9 / 10 ? T.warning : T.info);

    char pct[12];
    if (r->volume == 0)
        rat_snprintf(pct, sizeof pct, "%s", _("mute"));
    else
        rat_snprintf(pct, sizeof pct, "%u%%", percent(r->volume));
    gfx_text(&win, PCT_X, y + (ROW_H - 2 - fh) / 2, pct, text, sc);

    ui_button(&win, &T, MUTE_X, y + (ROW_H - 2 - MUTE_H) / 2, MUTE_W, MUTE_H,
              r->volume ? _("Mute") : _("Unmute"), 0, sc);
}

static void draw(void)
{
    int sc = gfx_font_scale(&win);
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.bg);
    if (!have_audio) {
        gfx_text(&win, NAME_X, HEIGHT / 2 - 8, _("No sound service."), T.text, sc);
        gfx_show(&win);
        return;
    }
    draw_row(0, TOP);
    gfx_fill(&win, 8, APPS_Y - 5, WIDTH - 16, 1, T.rule);

    if (app_count == 0)
        gfx_text(&win, NAME_X, APPS_Y + 8, _("No app is playing sound."), T.dim, sc);
    for (int i = 1; i <= app_count; i++) {
        int y = row_y(i);
        if (y >= 0)
            draw_row(i, y);
    }
    if (app_count > VISIBLE) {          /* where the rows shown are in the list */
        int track = VISIBLE * ROW_H;
        int h = track * VISIBLE / app_count;
        int y = APPS_Y + (track - h) * top / (app_count - VISIBLE);
        gfx_fill(&win, WIDTH - 5, APPS_Y, 3, track, T.sb_track);
        gfx_fill(&win, WIDTH - 5, y, 3, h, T.sb_thumb);
    }

    ui_strip(&win, &T, 0, HEIGHT - HINT_H, WIDTH, HINT_H, 1);
    if (protected)
        gfx_text(&win, NAME_X, HEIGHT - HINT_H + 5,
                 _("Up/Down choose  Left/Right 5%  M mute  Esc close"), T.dim, sc);
    else
        gfx_text(&win, NAME_X, HEIGHT - HINT_H + 5, _("The speaker protection is off."),
                 T.warning, sc);
    gfx_show(&win);
}

/* Keep the selected row in sight. */
static void scroll_to_sel(void)
{
    if (sel == 0)
        return;
    if (sel - 1 < top) top = sel - 1;
    if (sel - 1 >= top + VISIBLE) top = sel - VISIBLE;
    if (top > app_count - VISIBLE) top = app_count - VISIBLE;
    if (top < 0) top = 0;
}

/* ---- Input ----------------------------------------------------------------- */

static int key(const struct input_key *k)              /* 1: go on, 0: close */
{
    int ext = k->extended;
    struct row *r = row_at(sel);
    switch (k->scancode) {
    case 0x01: return 0;                                /* Esc */
    case 0x48: if (ext && sel > 0) sel--; break;        /* Up */
    case 0x50: if (ext && sel < app_count) sel++; break; /* Down */
    case 0x4B: if (ext) set_row(sel, step(r->volume, -1), 1); break;   /* Left */
    case 0x4D: if (ext) set_row(sel, step(r->volume, +1), 1); break;   /* Right */
    case 0x47: if (ext) set_row(sel, 0, 1); break;      /* Home */
    case 0x4F: if (ext) set_row(sel, AUDIO_VOLUME_UNITY, 1); break;      /* End */
    default:
        if (k->ascii == 'm' || k->ascii == 'M')
            toggle_mute(sel);
    }
    scroll_to_sel();
    return 1;
}

static int row_under(int y)
{
    if (y >= TOP && y < TOP + ROW_H)
        return 0;
    if (y < APPS_Y)
        return -1;
    int i = (y - APPS_Y) / ROW_H + top + 1;
    return y < APPS_Y + VISIBLE * ROW_H && i <= app_count ? i : -1;
}

static void slide(int i, int x, int save)
{
    set_row(i, (x - TRACK_X) * AUDIO_VOLUME_UNITY / TRACK_W, save);
}

static void mouse(const struct gfx_event *ev)
{
    if (ev->kind == WIN_MOUSE_PRESS && (ev->buttons & INPUT_BUTTON_LEFT)) {
        int i = row_under(ev->y);
        if (i < 0)
            return;
        sel = i;
        if (ev->x >= MUTE_X && ev->x < MUTE_X + MUTE_W) {
            toggle_mute(i);
        } else if (ev->x >= TRACK_X - 6 && ev->x <= TRACK_X + TRACK_W + 6) {
            dragging = i;
            slide(i, ev->x, 0);
        }
    } else if (ev->kind == WIN_MOUSE_MOVE && dragging >= 0) {
        slide(dragging, ev->x, 0);
    } else if (ev->kind == WIN_MOUSE_RELEASE && dragging >= 0) {
        slide(dragging, ev->x, 1);                      /* saved once, here */
        dragging = -1;
    }
}

int main(void)
{
    textdomain("volumemixerdlg");
    ui_theme_load(&T);
    if (gfx_open_dialog(&win, WIDTH, HEIGHT, _("Volume Mixer")) < 0)
        return 2;
    gfx_default_font(&win, &uifont);
    gfx_request_focus(&win);
    refresh();
    draw();

    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, 100);               /* the meters move 10 times a second */
        if (ev.type == GFX_EVENT_TIMEOUT) {
            if (dragging < 0)
                refresh();
        } else if (ev.type == WIN_EVENT_KEY && ev.key.pressed) {
            if (!key(&ev.key))
                break;
        } else if (ev.type == WIN_EVENT_MOUSE) {
            mouse(&ev);
        } else if (ev.type == WIN_EVENT_CLOSE) {
            break;
        } else if (ev.type == WIN_EVENT_LOOK) {
            ui_theme_use(&T, ev.theme);
        } else {
            continue;
        }
        draw();
    }
    gfx_close(&win);
    return 0;
}
