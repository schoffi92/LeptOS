/*
 * padset - the Game Controllers panel (Settings > Game Controllers).
 *
 *   padset
 *
 * The top shows a controller as it is now, read 30 times a second from
 * inputd (rat/pad.h): a pad in the standard layout as a drawing of a pad
 * (its sticks with their dead zones, the triggers, every button lit while
 * it is held), any other pad as its numbered buttons, its axes and its
 * hat. With more than one plugged in, Page Up / Page Down (or the arrows
 * beside its name) choose which.
 *
 * Below, the settings of that model of pad (all pads with its USB ids):
 *
 *   dead zones   how far each stick moves before it counts, 0..50%;
 *                inputd stretches the rest, so the edge still reads full
 *   calibrate    let go of everything (its rest), then move the sticks
 *                round and press the triggers (their ends): for a pad that
 *                rests off centre or does not reach full
 *   remap        press each button the panel names in turn (Esc skips
 *                one, Backspace goes back): swaps buttons on a standard
 *                pad, or makes a HID pad standard
 *   rumble       the big motor, then the small one
 *   reset        the model's own ways again
 *
 * Every change applies at once (inputd, PAD_CONFIG) and is saved at once in
 * ~/.config/gamepads (lib/padcfg.h), which the desktop hands to inputd at
 * the next login; so there is no OK button. Calibrating and remapping read
 * what the driver fed (PAD_RAWSTATE), so old settings do not get in the way.
 */

#include "rat.h"
#include "gfx.h"
#include "uifont.h"
#include "uitheme.h"
#include "userdir.h"
#include "padcfg.h"
#include "libintl.h"
#include <rat/pad.h>

#define _(s)  gettext(s)
#define N_(s) (s)

#define WIDTH    600
#define HEAD_H   34
#define VIEW_Y   (HEAD_H + 4)
#define VIEW_H   214
#define ROWS_Y   (VIEW_Y + VIEW_H + 6)
#define ROW_H    30
#define NROWS    6
#define HINT_H   26
#define HEIGHT   (ROWS_Y + NROWS * ROW_H + 8 + HINT_H)
#define VAL_X    330
#define BTN_W    200

static struct gfx_window win;
static struct gfx_font uifont;
static struct ui_theme T;
static int64_t input = -1;

static struct pad_list list;            /* what inputd lists */
static int cur;                         /* the pad shown: list.pad[cur] */
static struct pad_raw st, raw;          /* its state (with settings) and as fed */
static int have;                        /* st and raw are read */
static struct padcfg_set cfgs;          /* ~/.config/gamepads */
static char cfg_path[320];
static int sel;                         /* the row */
static char note[128];                  /* a message under the rows, for a while */
static int64_t note_until;
static int64_t weak_at;                 /* the rumble test's second half; 0 none */

/* ---- inputd ---------------------------------------------------------------- */

static int64_t call(const void *req, size_t len, void *reply, size_t rlen)
{
    if (input < 0)
        input = sys_lookup("input");
    if (input < 0)
        return RAT_ENOENT;
    int64_t n = sys_call((uint64_t)input, req, len, reply, rlen);
    if (n < (int64_t)sizeof(int64_t)) {
        input = -1;
        return RAT_ENOENT;
    }
    return *(int64_t *)reply;
}

static const struct pad_info *pad(void)
{
    return cur < (int)list.n ? &list.pad[cur] : 0;
}

static void say(const char *text)
{
    rat_snprintf(note, sizeof note, "%s", text);
    note_until = sys_clock() + 3000000000LL;
}

/* List the pads again; keep showing the same one if it is still there. */
static void relist(void)
{
    uint32_t serial = pad() ? pad()->serial : 0;
    struct pad_request rq = { .op = PAD_LIST };
    if (call(&rq, sizeof rq, &list, sizeof list) < 0)
        list.n = 0;
    cur = 0;
    for (uint32_t i = 0; i < list.n; i++)
        if (list.pad[i].serial == serial)
            cur = (int)i;
}

/* Read the shown pad's state; 1 if anything changed. */
static int poll(void)
{
    const struct pad_info *p = pad();
    if (!p) {
        int was = have;
        have = 0;
        return was;
    }
    struct pad_state s;
    struct pad_request rq = { .op = PAD_STATE, .id = p->id };
    struct pad_raw a = st, b = raw;
    if (call(&rq, sizeof rq, &s, sizeof s) < 0) {
        have = 0;
        relist();
        return 1;
    }
    st = s.raw;
    rq.op = PAD_RAWSTATE;
    if (call(&rq, sizeof rq, &s, sizeof s) == 0)
        raw = s.raw;
    int changed = !have || memcmp(&a, &st, sizeof a) || memcmp(&b, &raw, sizeof b);
    have = 1;
    return changed;
}

/* ---- the settings ---------------------------------------------------------- */

static struct pad_config *conf(void)
{
    const struct pad_info *p = pad();
    return p ? padcfg_find(&cfgs, p->vendor, p->product, 1) : 0;
}

/* Save the file and hand the shown model's settings to inputd. */
static void apply(void)
{
    struct pad_config *c = conf();
    if (!c)
        return;
    int64_t st_push = padcfg_push_one(c);
    if (st_push == RAT_EPERM)
        say(_("Only the user at the screen can change the controllers."));
    else if (st_push < 0)
        say(_("The pad service refused the settings."));
    if (padcfg_save(cfg_path, &cfgs) < 0)
        say(_("The settings could not be saved."));
    relist();                           /* a mapping can make the pad standard */
}

/* ---- calibrating ----------------------------------------------------------- */

enum { NORMAL, CAL_REST, CAL_MOVE, MAP_START, MAP } mode;
static struct pad_raw rest;             /* the pad at rest (calibrating, remapping) */
static int16_t lo[PAD_RAW_AXES], hi[PAD_RAW_AXES];

static void cal_track(void)
{
    for (int a = 0; a < raw.naxes && a < PAD_RAW_AXES; a++) {
        if (raw.axis[a] < lo[a]) lo[a] = raw.axis[a];
        if (raw.axis[a] > hi[a]) hi[a] = raw.axis[a];
    }
}

static void cal_finish(void)
{
    struct pad_config *c = conf();
    if (!c)
        return;
    int n = 0;
    c->calibrated = 0;
    for (int a = 0; a < rest.naxes && a < PAD_RAW_AXES; a++) {
        if (hi[a] - lo[a] < 8000)
            continue;                   /* not moved: left as it is */
        c->cal[a] = (struct pad_cal){ .min = lo[a], .center = rest.axis[a], .max = hi[a] };
        c->calibrated |= (uint8_t)(1u << a);
        n++;
    }
    apply();
    say(n ? _("Calibrated.") : _("Nothing moved: not calibrated."));
}

/* ---- remapping ------------------------------------------------------------- */

enum { T_BUTTON, T_AXIS, T_TRIGGER };
static const struct target {
    const char *key;                    /* the padmap target */
    const char *prompt;
    int kind;
    const char *standard;               /* its source on a standard pad */
} targets[] = {
    { "a", N_("Press A (the lowest face button)"), T_BUTTON, "b0" },
    { "b", N_("Press B (the right face button)"), T_BUTTON, "b1" },
    { "x", N_("Press X (the left face button)"), T_BUTTON, "b2" },
    { "y", N_("Press Y (the top face button)"), T_BUTTON, "b3" },
    { "leftshoulder", N_("Press the left shoulder button (LB, L1)"), T_BUTTON, "b4" },
    { "rightshoulder", N_("Press the right shoulder button (RB, R1)"), T_BUTTON, "b5" },
    { "back", N_("Press Back (View, Select)"), T_BUTTON, "b6" },
    { "start", N_("Press Start (Menu, Options)"), T_BUTTON, "b7" },
    { "leftstick", N_("Press the left stick in"), T_BUTTON, "b8" },
    { "rightstick", N_("Press the right stick in"), T_BUTTON, "b9" },
    { "guide", N_("Press the Guide button (Xbox, PS, Home)"), T_BUTTON, "b10" },
    { "misc1", N_("Press Share, or the touchpad"), T_BUTTON, "b11" },
    { "dpup", N_("Press the D-pad up"), T_BUTTON, "h0.1" },
    { "dpright", N_("Press the D-pad right"), T_BUTTON, "h0.2" },
    { "dpdown", N_("Press the D-pad down"), T_BUTTON, "h0.4" },
    { "dpleft", N_("Press the D-pad left"), T_BUTTON, "h0.8" },
    { "leftx", N_("Push the left stick right"), T_AXIS, "a0" },
    { "lefty", N_("Push the left stick down"), T_AXIS, "a1" },
    { "rightx", N_("Push the right stick right"), T_AXIS, "a2" },
    { "righty", N_("Push the right stick down"), T_AXIS, "a3" },
    { "lefttrigger", N_("Press the left trigger (LT, L2)"), T_TRIGGER, "a4" },
    { "righttrigger", N_("Press the right trigger (RT, R2)"), T_TRIGGER, "a5" },
};
#define NTARGETS ((int)(sizeof targets / sizeof targets[0]))
#define SRC_MAX 12

static int step;                        /* the target asked for */
static int armed;                       /* everything let go since the last one */
static char chosen[NTARGETS][SRC_MAX];  /* "" skipped */
static char before[PAD_MAP_MAX];        /* the mapping when remapping began */
static int before_standard;             /* the pad was standard without it */

static int iabs(int v) { return v < 0 ? -v : v; }

/* The source a target had before (in the old mapping, else the standard
   layout's on a standard pad); "" none. */
static void old_source(int t, char *out)
{
    out[0] = 0;
    size_t kn = strlen(targets[t].key);
    for (const char *s = before; *s;) {
        const char *e = s;
        while (*e && *e != ',')
            e++;
        if ((size_t)(e - s) > kn && s[kn] == ':' && !memcmp(s, targets[t].key, kn)) {
            size_t n = (size_t)(e - s) - kn - 1;
            if (n >= SRC_MAX)
                n = SRC_MAX - 1;
            memcpy(out, s + kn + 1, n);
            out[n] = 0;
            return;
        }
        s = *e ? e + 1 : e;
    }
    if (!before[0] && before_standard)
        rat_snprintf(out, SRC_MAX, "%s", targets[t].standard);
}

/* Everything back at rest: no button but those held at the start, the hat
   centred, every axis near where it rested. */
static int at_rest(void)
{
    if ((raw.buttons & ~rest.buttons) || raw.hat)
        return 0;
    for (int a = 0; a < raw.naxes && a < PAD_RAW_AXES; a++)
        if (iabs(raw.axis[a] - rest.axis[a]) > 8000)
            return 0;
    return 1;
}

/* What the user is doing now, as a source for target t; 0 if nothing yet. */
static int detect(int t, char *src)
{
    int kind = targets[t].kind;
    uint32_t pressed = raw.buttons & ~rest.buttons;
    if (pressed && kind != T_AXIS) {
        rat_snprintf(src, SRC_MAX, "b%d", __builtin_ctz(pressed));
        return 1;
    }
    if (raw.hat && kind == T_BUTTON) {
        rat_snprintf(src, SRC_MAX, "h0.%d", raw.hat & -raw.hat);
        return 1;
    }
    for (int a = 0; a < raw.naxes && a < PAD_RAW_AXES; a++) {
        int d = raw.axis[a] - rest.axis[a];
        if (iabs(d) < 20000)
            continue;
        if (kind == T_AXIS)
            rat_snprintf(src, SRC_MAX, d > 0 ? "a%d" : "a%d~", a);
        else if (rest.axis[a] < -24000)            /* rests at its low end: a trigger */
            rat_snprintf(src, SRC_MAX, "a%d", a);
        else
            rat_snprintf(src, SRC_MAX, d > 0 ? "+a%d" : "-a%d", a);
        return 1;
    }
    return 0;
}

static void map_finish(void)
{
    struct pad_config *c = conf();
    if (!c)
        return;
    char map[PAD_MAP_MAX], std[PAD_MAP_MAX];
    size_t n = 0, m = 0;
    map[0] = std[0] = 0;
    for (int t = 0; t < NTARGETS; t++) {
        char src[SRC_MAX];
        if (chosen[t][0])
            rat_snprintf(src, sizeof src, "%s", chosen[t]);
        else
            old_source(t, src);
        if (src[0] && n + strlen(targets[t].key) + strlen(src) + 3 < sizeof map)
            n += (size_t)rat_snprintf(map + n, sizeof map - n, "%s%s:%s", n ? "," : "",
                                      targets[t].key, src);
        if (m + strlen(targets[t].key) + strlen(targets[t].standard) + 3 < sizeof std)
            m += (size_t)rat_snprintf(std + m, sizeof std - m, "%s%s:%s", m ? "," : "",
                                      targets[t].key, targets[t].standard);
    }
    /* the standard layout on a standard pad is no mapping at all */
    if (before_standard && !strcmp(map, std))
        map[0] = 0;
    rat_snprintf(c->map, sizeof c->map, "%s", map);
    apply();
    say(map[0] ? _("The new layout is in use.") : _("The pad's own layout is in use."));
}

static void map_tick(void)
{
    if (!armed) {
        armed = at_rest();
        return;
    }
    char src[SRC_MAX];
    if (!detect(step, src))
        return;
    rat_snprintf(chosen[step], SRC_MAX, "%s", src);
    armed = 0;
    if (++step == NTARGETS) {
        mode = NORMAL;
        map_finish();
    }
}

/* ---- the rows -------------------------------------------------------------- */

static void activate(int row)
{
    const struct pad_info *p = pad();
    struct pad_config *c = conf();
    if (!p || !c) {
        say(_("No game controller is plugged in."));
        return;
    }
    switch (row) {
    case 2:
        mode = CAL_REST;
        break;
    case 3:
        mode = MAP_START;
        break;
    case 4: {
        struct pad_rumble r = { .op = PAD_RUMBLE, .id = p->id, .strong = 45000, .ms = 600 };
        struct pad_reply rep;
        if (!(p->flags & PAD_F_RUMBLE) || call(&r, sizeof r, &rep, sizeof rep) < 0)
            say(_("This controller cannot rumble."));
        else
            weak_at = sys_clock() + 750000000LL;
        break;
    }
    case 5:
        padcfg_defaults(c, p->vendor, p->product);
        apply();
        say(_("The controller's own settings are back."));
        break;
    }
}

static void change_dz(int row, int dir)
{
    struct pad_config *c = conf();
    if (!c || row > 1)
        return;
    int v = c->deadzone[row] + dir * 5;
    v = v < 0 ? 0 : v > PAD_DEADZONE_MAX ? PAD_DEADZONE_MAX : v;
    if (v == c->deadzone[row])
        return;
    c->deadzone[row] = (uint8_t)v;
    apply();
}

/* ---- drawing --------------------------------------------------------------- */

static int sc, fh;

static void disc(int cx, int cy, int r, uint32_t c)
{
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r)
            dx++;
        gfx_fill(&win, cx - dx, cy + dy, 2 * dx + 1, 1, c);
    }
}

static void label_at(int cx, int cy, const char *s, uint32_t c)
{
    gfx_text(&win, cx - gfx_text_width(&win, s, sc) / 2, cy - fh / 2, s, c, sc);
}

static uint32_t lit(int on) { return on ? T.primary : T.btn; }

/* A stick: its ring, the dead zone, where it is as fed (a small square)
   and as programs read it (the dot). */
static void stick(int cx, int cy, int ax, int pressed, int dz)
{
    const int R = 38;
    disc(cx, cy, R + 2, T.ink);
    disc(cx, cy, R, pressed ? T.primary : T.field);
    if (dz)
        disc(cx, cy, R * dz / 100, T.sb_track);
    int rx = cx + raw.axis[ax] * R / 32768, ry = cy + raw.axis[ax + 1] * R / 32768;
    ui_outline(&win, rx - 4, ry - 4, 9, 9, 1, T.dim);
    disc(cx + st.axis[ax] * R / 32768, cy + st.axis[ax + 1] * R / 32768, 6, T.danger);
}

static void trigger(int x, int y, int v, const char *name)
{
    int h = 56, f = (v + 32768) * h / 65535;
    gfx_fill(&win, x - 1, y - 1, 16, h + 2, T.ink);
    gfx_fill(&win, x, y, 14, h, T.field);
    gfx_fill(&win, x, y + h - f, 14, f, T.primary);
    label_at(x + 7, y + h + fh / 2 + 4, name, T.text);
}

static void face(int cx, int cy, int on, const char *name)
{
    disc(cx, cy, 13, T.ink);
    disc(cx, cy, 12, lit(on));
    label_at(cx, cy, name, on ? T.primary_text : T.btn_text);
}

static void small_button(int cx, int cy, int w, int on, const char *name)
{
    gfx_fill(&win, cx - w / 2 - 1, cy - 9, w + 2, 18, T.ink);
    gfx_fill(&win, cx - w / 2, cy - 8, w, 16, lit(on));
    label_at(cx, cy, name, on ? T.primary_text : T.btn_text);
}

static void draw_standard(void)
{
    const struct pad_config *c = conf();
    int y0 = VIEW_Y;
    uint32_t b = st.buttons;
    trigger(40, y0 + 14, st.axis[PAD_AXIS_LT], "LT");
    trigger(WIDTH - 54, y0 + 14, st.axis[PAD_AXIS_RT], "RT");
    small_button(150, y0 + 18, 80, b & PAD_LB, "LB");
    small_button(WIDTH - 150, y0 + 18, 80, b & PAD_RB, "RB");
    stick(150, y0 + 90, PAD_AXIS_LX, b & PAD_LSTICK, c ? c->deadzone[0] : 0);
    stick(WIDTH - 220, y0 + 160, PAD_AXIS_RX, b & PAD_RSTICK, c ? c->deadzone[1] : 0);
    int dx = 220, dy = y0 + 160;        /* the D-pad */
    small_button(dx, dy - 22, 22, st.hat & PAD_HAT_UP, "");
    small_button(dx, dy + 22, 22, st.hat & PAD_HAT_DOWN, "");
    small_button(dx - 22, dy, 22, st.hat & PAD_HAT_LEFT, "");
    small_button(dx + 22, dy, 22, st.hat & PAD_HAT_RIGHT, "");
    int fx = WIDTH - 150, fy = y0 + 90;
    face(fx, fy + 28, b & PAD_A, "A");
    face(fx + 28, fy, b & PAD_B, "B");
    face(fx - 28, fy, b & PAD_X, "X");
    face(fx, fy - 28, b & PAD_Y, "Y");
    small_button(WIDTH / 2 - 52, y0 + 80, 44, b & PAD_BACK, _("Back"));
    small_button(WIDTH / 2 + 52, y0 + 80, 44, b & PAD_START, _("Start"));
    disc(WIDTH / 2, y0 + 56, 15, T.ink);
    disc(WIDTH / 2, y0 + 56, 14, lit(b & PAD_GUIDE));
    if (pad() && pad()->nbuttons > 11)
        small_button(WIDTH / 2, y0 + 112, 44, b & PAD_MISC, _("Share"));
}

/* Any other pad: its buttons by number, its axes as bars, its hat. */
static void draw_raw(void)
{
    int y0 = VIEW_Y + 8;
    for (int i = 0; i < st.nbuttons && i < PAD_RAW_BUTTONS; i++) {
        char n[4];
        rat_snprintf(n, sizeof n, "%d", i + 1);
        small_button(40 + (i % 12) * 44, y0 + 12 + (i / 12) * 26, 36, (st.buttons >> i) & 1, n);
    }
    int ay = y0 + 96;
    for (int a = 0; a < st.naxes && a < PAD_RAW_AXES; a++) {
        int x = 24 + (a % 4) * 140, y = ay + (a / 4) * 40;
        char n[8];
        rat_snprintf(n, sizeof n, "%d", a + 1);
        gfx_text(&win, x, y, n, T.text, sc);
        gfx_fill(&win, x + 20, y + 2, 100, 10, T.field);
        gfx_fill(&win, x + 20 + (st.axis[a] + 32768) * 96 / 65535, y, 4, 14, T.primary);
    }
    int hx = WIDTH - 70, hy = y0 + 150;
    small_button(hx, hy - 22, 22, st.hat & PAD_HAT_UP, "");
    small_button(hx, hy + 22, 22, st.hat & PAD_HAT_DOWN, "");
    small_button(hx - 22, hy, 22, st.hat & PAD_HAT_LEFT, "");
    small_button(hx + 22, hy, 22, st.hat & PAD_HAT_RIGHT, "");
}

static const char *type_name(int t)
{
    switch (t) {
    case PAD_TYPE_XBOX360: return "Xbox 360";
    case PAD_TYPE_XBOXONE: return "Xbox One / Series";
    case PAD_TYPE_PS4: return "DualShock 4";
    case PAD_TYPE_PS5: return "DualSense";
    case PAD_TYPE_MAPPED: return _("HID, mapped");
    }
    return "HID";
}

static const char *row_label(int r)
{
    static const char *const labels[NROWS] = {
        N_("Left stick dead zone"), N_("Right stick dead zone"), N_("Calibrate..."),
        N_("Remap buttons..."), N_("Test rumble"), N_("Reset this controller"),
    };
    return _(labels[r]);
}

static void draw_rows(void)
{
    const struct pad_config *c = conf();
    const struct pad_info *p = pad();
    for (int r = 0; r < NROWS; r++) {
        int y = ROWS_Y + r * ROW_H;
        int ty = y + (ROW_H - 2 - fh) / 2;
        if (r == sel)
            ui_outline(&win, 6, y, WIDTH - 12, ROW_H - 2, 2, T.sel);
        if (r < 2) {
            gfx_text(&win, 16, ty, row_label(r), T.text, sc);
            char v[24];
            rat_snprintf(v, sizeof v, "<  %d%%  >", c ? c->deadzone[r] : 0);
            gfx_text(&win, VAL_X, ty, v, T.text, sc);
        } else {
            ui_button(&win, &T, 16, y + 3, BTN_W, ROW_H - 8, row_label(r), 0, sc);
            const char *state = "";
            if (r == 2)
                state = c && c->calibrated ? _("calibrated") : _("not calibrated");
            else if (r == 3)
                state = c && c->map[0] ? _("remapped") : _("its own layout");
            else if (r == 4 && p && !(p->flags & PAD_F_RUMBLE))
                state = _("cannot rumble");
            gfx_text(&win, VAL_X, ty, state, T.dim, sc);
        }
    }
}

/* Calibrating or remapping: what to do, instead of the rows. */
static void draw_steps(void)
{
    int y = ROWS_Y + 10;
    const char *line1 = "", *line2 = "";
    char buf[96];
    if (mode == CAL_REST) {
        line1 = _("Let go of the sticks and the triggers.");
        line2 = _("Then press Enter.");
    } else if (mode == CAL_MOVE) {
        line1 = _("Move both sticks all the way round, and press both triggers fully.");
        line2 = _("Then press Enter.");
    } else if (mode == MAP_START) {
        line1 = _("Let go of everything, then press Enter to begin.");
        line2 = _("Then press each button the panel names. Esc skips one, Backspace goes back.");
    } else if (mode == MAP) {
        rat_snprintf(buf, sizeof buf, "%d / %d", step + 1, NTARGETS);
        gfx_text(&win, 16, y, buf, T.dim, sc);
        line1 = _(targets[step].prompt);
        line2 = armed ? "" : _("(let go first)");
        y += fh + 10;
    }
    gfx_text(&win, 16, y, line1, T.text, sc);
    gfx_text(&win, 16, y + fh + 8, line2, T.dim, sc);
    if (mode == CAL_MOVE)                   /* how far each axis has gone */
        for (int a = 0; a < rest.naxes && a < PAD_RAW_AXES; a++) {
            int x = 16 + (a % 4) * 140, yy = y + 2 * fh + 30 + (a / 4) * 22;
            gfx_fill(&win, x, yy, 120, 10, T.field);
            int l = (lo[a] + 32768) * 120 / 65535, h = (hi[a] + 32768) * 120 / 65535;
            gfx_fill(&win, x + l, yy, h - l + 1, 10, T.primary);
        }
}

static void draw(void)
{
    sc = gfx_font_scale(&win);
    fh = (win.font ? win.font->height : 8) * sc;
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.bg);
    ui_strip(&win, &T, 0, 0, WIDTH, HEAD_H, 0);
    const struct pad_info *p = pad();
    if (!p) {
        gfx_text(&win, 16, (HEAD_H - fh) / 2, _("No game controller is plugged in."), T.text, sc);
        gfx_text(&win, 16, VIEW_Y + 20, _("Plug one in: it shows here at once."), T.dim, sc);
    } else {
        char head[96];
        rat_snprintf(head, sizeof head, "%s  (%s, %04x:%04x)", p->name, type_name(p->type),
                     p->vendor, p->product);
        int x = list.n > 1 ? 34 : 16;
        gfx_text(&win, x, (HEAD_H - fh) / 2, head, T.text, sc);
        if (list.n > 1) {
            gfx_text(&win, 12, (HEAD_H - fh) / 2, "<", T.text, sc);
            gfx_text(&win, WIDTH - 22, (HEAD_H - fh) / 2, ">", T.text, sc);
        }
        if (have)
            (p->flags & PAD_F_STANDARD) ? draw_standard() : draw_raw();
    }
    gfx_fill(&win, 8, ROWS_Y - 4, WIDTH - 16, 1, T.rule);
    if (mode == NORMAL)
        draw_rows();
    else
        draw_steps();

    ui_strip(&win, &T, 0, HEIGHT - HINT_H, WIDTH, HINT_H, 1);
    const char *hint;
    if (note[0] && sys_clock() < note_until)
        hint = note;
    else if (mode != NORMAL)
        hint = _("Enter go on   Esc cancel");
    else
        hint = list.n > 1 ? _("Up/Down choose   Left/Right change   PgUp/PgDn controller   Esc close")
                          : _("Up/Down choose   Left/Right change   Enter do   Esc close");
    gfx_text(&win, 12, HEIGHT - HINT_H + (HINT_H - fh) / 2, hint, T.dim, sc);
    gfx_show(&win);
}

/* ---- input ----------------------------------------------------------------- */

static void choose_pad(int dir)
{
    if (list.n < 2 || mode != NORMAL)
        return;
    cur = (cur + dir + (int)list.n) % (int)list.n;
    have = 0;
    poll();
}

static int key(const struct input_key *k)              /* 0: close */
{
    int sc_ = k->scancode, ext = k->extended;
    if (mode != NORMAL) {
        if (sc_ == 0x01) {                              /* Esc */
            if (mode == MAP) {                          /* skip this one */
                chosen[step][0] = 0;
                armed = 0;
                if (++step == NTARGETS) {
                    mode = NORMAL;
                    map_finish();
                }
            } else {
                mode = NORMAL;
                say(_("Cancelled."));
            }
        } else if (sc_ == 0x0E && mode == MAP && step > 0) {    /* Backspace */
            step--;
            chosen[step][0] = 0;
            armed = 0;
        } else if (sc_ == 0x1C) {                       /* Enter */
            rest = raw;
            if (mode == CAL_REST) {
                for (int a = 0; a < PAD_RAW_AXES; a++)
                    lo[a] = hi[a] = rest.axis[a];
                mode = CAL_MOVE;
            } else if (mode == CAL_MOVE) {
                mode = NORMAL;
                cal_finish();
            } else if (mode == MAP_START) {
                struct pad_config *c = conf();
                rat_snprintf(before, sizeof before, "%s", c ? c->map : "");
                /* standard without a mapping: listed so, and not by ours */
                before_standard = pad() && (pad()->flags & PAD_F_STANDARD) &&
                                  !(c && c->map[0] && pad()->type == PAD_TYPE_MAPPED);
                for (int t = 0; t < NTARGETS; t++)
                    chosen[t][0] = 0;
                step = 0;
                armed = 0;
                mode = MAP;
            }
        }
        return 1;
    }
    switch (sc_) {
    case 0x01: return 0;
    case 0x48: if (ext && sel > 0) sel--; break;
    case 0x50: if (ext && sel < NROWS - 1) sel++; break;
    case 0x4B: if (ext) change_dz(sel, -1); break;
    case 0x4D: if (ext) change_dz(sel, 1); break;
    case 0x49: if (ext) choose_pad(-1); break;          /* Page Up */
    case 0x51: if (ext) choose_pad(1); break;           /* Page Down */
    case 0x1C: activate(sel); break;
    }
    return 1;
}

static void mouse(const struct gfx_event *ev)
{
    if (ev->kind != WIN_MOUSE_PRESS || !(ev->buttons & INPUT_BUTTON_LEFT) || mode != NORMAL)
        return;
    if (ev->y < HEAD_H) {
        if (ev->x < 30) choose_pad(-1);
        else if (ev->x > WIDTH - 30) choose_pad(1);
        return;
    }
    int r = (ev->y - ROWS_Y) / ROW_H;
    if (ev->y < ROWS_Y || r >= NROWS)
        return;
    sel = r;
    if (r < 2) {
        int w = gfx_text_width(&win, "<  50%  >", sc);
        if (ev->x >= VAL_X - 6 && ev->x < VAL_X + w / 3)
            change_dz(r, -1);
        else if (ev->x >= VAL_X + w * 2 / 3 && ev->x < VAL_X + w + 6)
            change_dz(r, 1);
    } else if (ev->x >= 16 && ev->x < 16 + BTN_W) {
        activate(r);
    }
}

int main(void)
{
    textdomain("padset");
    char home[256], appdata[300];
    if (!user_home(home, sizeof home))
        rat_snprintf(home, sizeof home, "/home");
    const char *la = rat_getenv("LOCALAPPDATA");
    if (la && la[0])
        rat_snprintf(appdata, sizeof appdata, "%s", la);
    else
        rat_snprintf(appdata, sizeof appdata, "%s/.config", home);
    rat_snprintf(cfg_path, sizeof cfg_path, "%s/gamepads", appdata);
    padcfg_load(cfg_path, &cfgs);

    ui_theme_load(&T);
    if (gfx_open_dialog(&win, WIDTH, HEIGHT, _("Game Controllers")) < 0)
        return 2;
    gfx_default_font(&win, &uifont);
    gfx_request_focus(&win);
    relist();
    poll();
    draw();

    int64_t next_list = sys_clock() + 1000000000LL;
    int dirty = 0;
    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, 30);
        if (ev.type == GFX_EVENT_TIMEOUT) {
            int64_t now = sys_clock();
            if (now >= next_list && mode == NORMAL) {
                uint32_t n = list.n;
                relist();
                next_list = now + 1000000000LL;
                if (list.n != n) {
                    have = 0;
                    dirty = 1;
                }
            }
            if (poll())
                dirty = 1;
            if (mode == CAL_MOVE)
                cal_track();
            else if (mode == MAP && have) {
                int s = step, a = armed;
                map_tick();
                if (s != step || a != armed)
                    dirty = 1;
            }
            if (weak_at && now >= weak_at && pad()) {
                struct pad_rumble r = { .op = PAD_RUMBLE, .id = pad()->id, .weak = 45000, .ms = 600 };
                struct pad_reply rep;
                call(&r, sizeof r, &rep, sizeof rep);
                weak_at = 0;
            }
            if (note[0] && now >= note_until) {
                note[0] = 0;
                dirty = 1;
            }
            if (!dirty)
                continue;
            dirty = 0;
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
