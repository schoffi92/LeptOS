/*
 * monitor - the graphical system monitor.
 *
 * Top left: how busy the CPU was, second by second, for the last minute;
 * with several processors, a small bar each beside it (the last second).
 * Top right: memory, uptime, and the sound device with a level meter.
 * Below: the processes, busiest first, with their share of the CPU over the
 * last second and their total CPU time. Select one (click, or Up/Down) and
 * press "End process" (or Delete) to stop it: the kernel lets anyone end
 * their own processes, and only root those of other users.
 *
 * Where the numbers come from:
 *   sys_procstat   the process list, memory, and CPU time. The kernel
 *                  charges each timer tick (100 a second) to whatever was
 *                  running when it came: a process, or the idle task. Two
 *                  snapshots a second apart give the shares.
 *   sys_cpuinfo    each processor's own ticks and idle ticks: its bar.
 *                  A process with threads on several processors can use
 *                  more than 100%.
 *   audiod         AUDIO_INFO, ten times a second: the loudest sample mixed
 *                  since the previous ask. (Asking restarts that measurement,
 *                  so two programs that both meter would share it; the tray
 *                  uses AUDIO_PEEK, which leaves it alone.)
 */

#include <math.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rat.h"
#include "gfx.h"
#include "audio.h"
#include "appearance.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define W 600
#define H 470
#define MAX_PROCS 256
#define HISTORY 60                      /* seconds of CPU graph */

/* Layout. */
#define GRAPH_X  10
#define GRAPH_Y  30
#define GRAPH_W  (HISTORY * 5)          /* 5 px per second */
#define GRAPH_H  80
#define INFO_X   330
#define TABLE_Y  128                    /* the column header */
#define ROW_H    18
#define FOOT_H   34                     /* the bar with the button, at the bottom */
#define ROWS     ((H - FOOT_H - TABLE_Y - ROW_H) / ROW_H)
#define BTN_W    120
#define BTN_X    (W - BTN_W - 10)
#define BTN_Y    (H - FOOT_H + 6)
#define BTN_H    22

/* Columns: x of each; the numeric ones are right-aligned at their x. */
#define COL_PID   58
#define COL_USER  72
#define COL_CPU   200
#define COL_TIME  262
#define COL_STATE 280
#define COL_NAME  330

#define BG        0xEEF1F4
#define PANEL     0xFFFFFF
#define INK       0x1E2A36
#define DIM       0x6B7B8C
#define LINE      0xC8D0D8
#define ACCENT    0x3A6EA5
#define SELECT    0xCFE0F3
#define GRAPH_BG  0x1E2A36
#define GRAPH_FG  0x5FB0E8
#define GRID      0x33475B

static struct gfx_window win;
static struct gfx_font uifont;
static int scale;                       /* gfx_font_scale: 2 built-in, 1 for a TTF */

/* ---- Data ----------------------------------------------------------------- */

struct row {
    struct rat_procinfo p;
    uint32_t cpu_tenths;                /* share over the last interval, 0.1% units */
};

static struct rat_procinfo snap[MAX_PROCS];
static struct row rows[MAX_PROCS];
static int nrows;
static struct rat_procstat stat_now;

/* The previous snapshot: ticks per pid, to get each process's share. */
static struct { uint64_t pid, ticks; } prev[MAX_PROCS];
static int nprev;
static uint64_t prev_ticks, prev_idle;

/* Each processor's busy % over the last interval (its ticks). */
#define MAX_CORES 32
static int ncores;
static uint8_t core_busy[MAX_CORES];
static uint64_t core_prev_ticks[MAX_CORES], core_prev_idle[MAX_CORES];

static uint8_t history[HISTORY];        /* busy %, oldest first */
static int have_history;

static uint64_t selected;               /* the selected pid, 0 = none */
static int scroll;                      /* first row shown */
static char status[96];

static int have_audio;
static struct audio_info audio;
static float level_db = -99.0f;         /* the meter, falling back slowly */

static const char *user_name(uint32_t uid)
{
    static struct { uint32_t uid; char name[12]; int set; } cache[16];
    for (int i = 0; i < 16; i++)
        if (cache[i].set && cache[i].uid == uid)
            return cache[i].name;
    static int next;
    int slot = next++ % 16;
    struct passwd *pw = getpwuid(uid);
    snprintf(cache[slot].name, sizeof cache[slot].name, "%s",
             pw && pw->pw_name ? pw->pw_name : "?");
    if (!pw)
        snprintf(cache[slot].name, sizeof cache[slot].name, "%u", uid);
    cache[slot].uid = uid;
    cache[slot].set = 1;
    return cache[slot].name;
}

static uint64_t prev_ticks_of(uint64_t pid, int *found)
{
    for (int i = 0; i < nprev; i++)
        if (prev[i].pid == pid) {
            *found = 1;
            return prev[i].ticks;
        }
    *found = 0;
    return 0;
}

static int busiest_first(const void *a, const void *b)
{
    const struct row *x = a, *y = b;
    if (x->cpu_tenths != y->cpu_tenths)
        return x->cpu_tenths > y->cpu_tenths ? -1 : 1;
    if (x->p.cpu_ticks != y->p.cpu_ticks)
        return x->p.cpu_ticks > y->p.cpu_ticks ? -1 : 1;
    return x->p.pid < y->p.pid ? -1 : 1;
}

static void sample_cores(void)
{
    long n = sysconf(_SC_NPROCESSORS_CONF);
    ncores = n < 1 ? 1 : n > MAX_CORES ? MAX_CORES : (int)n;
    for (int i = 0; i < ncores; i++) {
        struct rat_cpu c;
        if (sys_cpuinfo((uint64_t)i, &c) != 0)
            continue;
        uint64_t dt = c.ticks - core_prev_ticks[i], di = c.idle_ticks - core_prev_idle[i];
        core_busy[i] = !c.ticks || !dt ? 0 : di >= dt ? 0 : (uint8_t)((dt - di) * 100 / dt);
        core_prev_ticks[i] = c.ticks;
        core_prev_idle[i] = c.idle_ticks;
    }
}

/* A new snapshot from the kernel; shares are against the previous one. */
static void sample(void)
{
    sample_cores();
    stat_now = (struct rat_procstat){ .buffer = (uint64_t)snap, .max = MAX_PROCS };
    int64_t n = sys_procstat(&stat_now);
    if (n < 0)
        n = 0;
    uint64_t dt = stat_now.ticks - prev_ticks;
    uint64_t didle = stat_now.idle_ticks - prev_idle;

    nrows = (int)n;
    for (int i = 0; i < nrows; i++) {
        rows[i].p = snap[i];
        int found;
        uint64_t before = prev_ticks_of(snap[i].pid, &found);
        uint64_t used = snap[i].cpu_ticks - (found ? before : 0);
        rows[i].cpu_tenths = prev_ticks && dt ? (uint32_t)(used * 1000 / dt) : 0;
    }
    qsort(rows, (size_t)nrows, sizeof rows[0], busiest_first);

    if (prev_ticks && dt) {
        uint32_t busy = didle >= dt ? 0 : (uint32_t)((dt - didle) * 100 / dt);
        memmove(history, history + 1, HISTORY - 1);
        history[HISTORY - 1] = (uint8_t)busy;
        if (have_history < HISTORY)
            have_history++;
    }

    nprev = nrows;
    for (int i = 0; i < nrows; i++) {
        prev[i].pid = snap[i].pid;
        prev[i].ticks = snap[i].cpu_ticks;
    }
    prev_ticks = stat_now.ticks;
    prev_idle = stat_now.idle_ticks;
}

/* The sound level: the loudest sample since the last ask, in dB below full
   scale. The meter jumps up at once and falls back 1.5 dB per update. */
static void sample_audio(void)
{
    have_audio = audio_get_info(&audio) == 0;
    float db = -99.0f;
    if (have_audio && audio.peak > 0)
        db = 20.0f * log10f((float)audio.peak / 32767.0f);
    level_db = db > level_db ? db : level_db - 1.5f;
    if (level_db < -99.0f)
        level_db = -99.0f;
}

/* ---- Drawing -------------------------------------------------------------- */

static void text(int x, int y, const char *s, uint32_t color)
{
    gfx_text(&win, x, y, s, color, scale);
}

static void text_right(int right, int y, const char *s, uint32_t color)
{
    gfx_text(&win, right - gfx_text_width(&win, s, scale), y, s, color, scale);
}

static void draw_graph(void)
{
    char buf[64];
    gfx_fill(&win, 0, 0, INFO_X - 10, TABLE_Y - 6, BG);
    uint32_t now = have_history ? history[HISTORY - 1] : 0;
    snprintf(buf, sizeof buf, "CPU  %u%%", now);
    text(GRAPH_X, 8, buf, INK);
    text_right(GRAPH_X + GRAPH_W, 8, _("last minute"), DIM);

    /* A bar per processor, between the two words, when there are several. */
    if (ncores > 1) {
        int bx = GRAPH_X + gfx_text_width(&win, "CPU  100%", scale) + 12;
        int room = GRAPH_X + GRAPH_W - gfx_text_width(&win, _("last minute"), scale) - 12 - bx;
        int bw = room / ncores - 2;
        if (bw > 10)
            bw = 10;
        for (int i = 0; i < ncores && bw >= 2; i++) {
            int x = bx + i * (bw + 2), h = core_busy[i] * 16 / 100;
            if (core_busy[i] && h == 0)
                h = 1;
            gfx_fill(&win, x, 6, bw, 16, GRAPH_BG);
            gfx_fill(&win, x, 6 + 16 - h, bw, h, GRAPH_FG);
        }
    }

    gfx_fill(&win, GRAPH_X, GRAPH_Y, GRAPH_W, GRAPH_H, GRAPH_BG);
    for (int q = 1; q < 4; q++)                          /* 25/50/75% lines */
        gfx_fill(&win, GRAPH_X, GRAPH_Y + GRAPH_H * q / 4, GRAPH_W, 1, GRID);
    for (int i = HISTORY - have_history; i < HISTORY; i++) {
        int h = history[i] * GRAPH_H / 100;
        if (history[i] && h == 0)
            h = 1;                                       /* show that it was not idle */
        gfx_fill(&win, GRAPH_X + i * 5, GRAPH_Y + GRAPH_H - h, 4, h, GRAPH_FG);
    }
}

static void draw_meter(void)
{
    int x = INFO_X, y = 92, w = W - 10 - INFO_X, h = 10;
    gfx_fill(&win, x, y, w, h, GRAPH_BG);
    /* -48 dB .. 0 dB across the bar. */
    float f = (level_db + 48.0f) / 48.0f;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    int lit = (int)(f * (float)w);
    for (int i = 0; i < lit; i++) {
        float at = (float)i / (float)w * 48.0f - 48.0f;    /* dB at this pixel */
        uint32_t c = at > -3.0f ? 0xE0533F : at > -12.0f ? 0xE8C547 : 0x5FC07A;
        gfx_fill(&win, x + i, y, 1, h, c);
    }
    for (int db = -36; db < 0; db += 12)                  /* ticks every 12 dB */
        gfx_fill(&win, x + (db + 48) * w / 48, y, 1, h, GRID);
    gfx_damage(&win, x, y, w, h);
}

static void draw_info(void)
{
    char buf[64];
    int x = INFO_X;
    gfx_fill(&win, x - 10, 0, W - x + 10, TABLE_Y - 6, BG);

    uint64_t total = stat_now.mem_total_kib, freek = stat_now.mem_free_kib;
    uint64_t used = total > freek ? total - freek : 0;
    snprintf(buf, sizeof buf, _("Memory  %llu / %llu MiB"), (unsigned long long)(used / 1024),
             (unsigned long long)(total / 1024));
    text(x, 8, buf, INK);
    int bw = W - 10 - x;
    gfx_fill(&win, x, 28, bw, 8, LINE);
    if (total)
        gfx_fill(&win, x, 28, (int)(used * (uint64_t)bw / total), 8, ACCENT);

    uint64_t s = stat_now.uptime_ns / 1000000000ull;
    snprintf(buf, sizeof buf, ngettext("Up %llu:%02llu:%02llu   %llu process", "Up %llu:%02llu:%02llu   %llu processes",
                                       (unsigned long)stat_now.total),
             (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60),
             (unsigned long long)(s % 60), (unsigned long long)stat_now.total);
    text(x, 44, buf, DIM);

    if (have_audio && audio.rate)
        snprintf(buf, sizeof buf, _("Sound  %s, %u Hz, %u playing"), audio.device, audio.rate,
                 audio.streams);
    else
        snprintf(buf, sizeof buf, _("Sound  %s"), have_audio ? _("no device") : _("no service"));
    text(x, 70, buf, INK);
    draw_meter();
}

static void cpu_text(char *buf, size_t size, uint32_t tenths)
{
    snprintf(buf, size, "%u.%u", tenths / 10, tenths % 10);
}

static void time_text(char *buf, size_t size, uint64_t ticks, uint64_t hz)
{
    uint64_t cs = hz ? ticks * 100 / hz : 0;            /* hundredths of a second */
    snprintf(buf, size, "%llu:%02llu.%01llu", (unsigned long long)(cs / 6000),
             (unsigned long long)(cs / 100 % 60), (unsigned long long)(cs / 10 % 10));
}

static const char *state_text(const struct rat_procinfo *p)
{
    if (p->flags & RAT_PROC_SUSPENDED)
        return _("new");
    return p->state == 0 ? _("run") : p->state == 1 ? _("exit") : _("zombie");
}

static int selected_index(void)
{
    for (int i = 0; i < nrows; i++)
        if (rows[i].p.pid == selected)
            return i;
    return -1;
}

/* Keep the selected row on screen. */
static void follow_selection(void)
{
    int i = selected_index();
    if (i >= 0 && i < scroll)
        scroll = i;
    if (i >= scroll + ROWS)
        scroll = i - ROWS + 1;
    if (scroll > nrows - ROWS)
        scroll = nrows - ROWS;
    if (scroll < 0)
        scroll = 0;
}

static void draw_table(void)
{
    char buf[32];
    int y = TABLE_Y;
    gfx_fill(&win, 0, y - 6, W, H - FOOT_H - y + 6, BG);
    gfx_fill(&win, 10, y, W - 20, ROW_H, LINE);
    text_right(COL_PID, y + 1, "PID", INK);
    text(COL_USER, y + 1, _("User"), INK);
    text_right(COL_CPU, y + 1, "CPU%", INK);
    text_right(COL_TIME, y + 1, _("Time"), INK);
    text(COL_STATE, y + 1, _("State"), INK);
    text(COL_NAME, y + 1, _("Name"), INK);

    gfx_fill(&win, 10, y + ROW_H, W - 20, ROWS * ROW_H, PANEL);
    for (int r = 0; r < ROWS && scroll + r < nrows; r++) {
        const struct row *row = &rows[scroll + r];
        int ry = y + ROW_H * (r + 1);
        if (row->p.pid == selected)
            gfx_fill(&win, 10, ry, W - 20, ROW_H, SELECT);
        snprintf(buf, sizeof buf, "%llu", (unsigned long long)row->p.pid);
        text_right(COL_PID, ry + 1, buf, INK);
        text(COL_USER, ry + 1, user_name(row->p.uid), INK);
        cpu_text(buf, sizeof buf, row->cpu_tenths);
        text_right(COL_CPU, ry + 1, buf, row->cpu_tenths ? INK : DIM);
        time_text(buf, sizeof buf, row->p.cpu_ticks, stat_now.tick_hz);
        text_right(COL_TIME, ry + 1, buf, DIM);
        text(COL_STATE, ry + 1, state_text(&row->p), DIM);
        snprintf(buf, sizeof buf, "%.16s", row->p.name);
        text(COL_NAME, ry + 1, buf, INK);
    }
}

static void draw_footer(void)
{
    int y = H - FOOT_H;
    gfx_fill(&win, 0, y, W, FOOT_H, BG);
    text(10, y + 9, status, DIM);
    int on = selected_index() >= 0;
    gfx_fill(&win, BTN_X, BTN_Y, BTN_W, BTN_H, on ? ACCENT : LINE);
    const char *label = _("End process");
    text(BTN_X + (BTN_W - gfx_text_width(&win, label, scale)) / 2, BTN_Y + 3, label,
         on ? 0xFFFFFF : DIM);
}

static void draw_all(void)
{
    draw_graph();
    draw_info();
    follow_selection();
    draw_table();
    draw_footer();
    gfx_damage(&win, 0, 0, W, H);
    gfx_show(&win);
}

/* ---- Actions -------------------------------------------------------------- */

static void end_selected(void)
{
    int i = selected_index();
    if (i < 0)
        return;
    struct rat_procinfo p = rows[i].p;
    char question[96];
    snprintf(question, sizeof question, _("End process %llu (%.16s)?"),
             (unsigned long long)p.pid, p.name);
    if (!gfx_confirm(question))
        return;
    int64_t r = sys_kill(p.pid);
    if (r == 0)
        snprintf(status, sizeof status, _("Ended %llu (%.16s)"), (unsigned long long)p.pid,
                 p.name);
    else if (r == RAT_EPERM)
        snprintf(status, sizeof status, _("Not allowed: %.16s is another user's"), p.name);
    else
        snprintf(status, sizeof status, _("Could not end %llu (error %lld)"),
                 (unsigned long long)p.pid, (long long)r);
    selected = 0;
}

static void move_selection(int delta)
{
    if (nrows == 0)
        return;
    int i = selected_index();
    i = i < 0 ? 0 : i + delta;
    if (i < 0) i = 0;
    if (i >= nrows) i = nrows - 1;
    selected = rows[i].p.pid;
}

static void on_click(int x, int y)
{
    if (x >= BTN_X && x < BTN_X + BTN_W && y >= BTN_Y && y < BTN_Y + BTN_H) {
        end_selected();
        return;
    }
    int r = (y - TABLE_Y - ROW_H) / ROW_H;
    if (y >= TABLE_Y + ROW_H && r < ROWS && scroll + r < nrows && x >= 10 && x < W - 10)
        selected = rows[scroll + r].p.pid;
}

/* ---- Main ----------------------------------------------------------------- */

/* The user's UI font (~/.config/appearance), if they chose one. */
static void load_font(void)
{
    struct passwd *pw = getpwuid(getuid());
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/.config/appearance", pw && pw->pw_dir ? pw->pw_dir : "/");
    struct appearance look;
    appearance_defaults(&look);
    if (appearance_load(cfg, &look) == 0 && look.font[0] &&
        gfx_load_font(look.font, &uifont) == 0)
        gfx_set_font(&win, &uifont);
}

static uint64_t now_ms(void)
{
    return (uint64_t)sys_clock() / 1000000;
}

int main(void)
{
    /* Its words: the pack's own catalogs (domain = the pack's name). */
    bindtextdomain("monitor", "/apps/monitor/locale");
    textdomain("monitor");
    if (gfx_open(&win, W, H, _("System Monitor")) < 0) {
        fprintf(stderr, "monitor: cannot open a window\n");
        return 1;
    }
    load_font();
    scale = gfx_font_scale(&win);

    sample();                           /* the baseline for the first shares */
    sample_audio();
    snprintf(status, sizeof status, _("Select a process to end it"));
    draw_all();

    uint64_t next_sample = now_ms() + 1000, next_meter = now_ms() + 100;
    for (;;) {
        struct gfx_event ev;
        uint64_t t = now_ms();
        gfx_wait_timeout(&win, &ev, next_meter > t ? next_meter - t : 1);
        int redraw = 0;
        switch (ev.type) {
        case WIN_EVENT_CLOSE:
            gfx_close(&win);
            return 0;
        case WIN_EVENT_MOUSE:
            if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT)) {
                on_click(ev.x, ev.y);
                redraw = 1;
            }
            break;
        case WIN_EVENT_KEY:
            if (!ev.key.pressed)
                break;
            redraw = 1;
            if (ev.key.extended && ev.key.scancode == 0x48)
                move_selection(-1);                     /* Up */
            else if (ev.key.extended && ev.key.scancode == 0x50)
                move_selection(1);                      /* Down */
            else if (ev.key.extended && ev.key.scancode == 0x49)
                move_selection(-ROWS);                  /* Page Up */
            else if (ev.key.extended && ev.key.scancode == 0x51)
                move_selection(ROWS);                   /* Page Down */
            else if (ev.key.extended && ev.key.scancode == 0x53)
                end_selected();                         /* Delete */
            else
                redraw = 0;
            break;
        default:
            break;
        }

        int meter = 0;
        if (now_ms() >= next_meter) {                   /* ten times a second */
            next_meter = now_ms() + 100;
            sample_audio();
            meter = 1;
        }
        if (now_ms() >= next_sample) {
            next_sample += 1000;
            if (next_sample < now_ms())
                next_sample = now_ms() + 1000;          /* fell behind (a dialog) */
            sample();
            redraw = 1;
        }
        if (redraw) {
            draw_all();
        } else if (meter) {
            draw_meter();
            gfx_show(&win);
        }
    }
}
