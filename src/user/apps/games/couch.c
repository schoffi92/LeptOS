/*
 * The couch view and the Super+G overlay (the Games app, games.c).
 *
 * games --couch: the whole screen (below the strip), for a game pad from
 * across the room: a row of big tiles, one per game, the chosen one's time
 * played and its achievements' badges under them. Left/Right on the D-pad,
 * the left stick or the keys choose; A or Enter plays (applaunch); B, Back
 * or Esc leaves. While the game it started runs, the pad is the game's:
 * the view does nothing until it has the focus again.
 *
 * games --overlay (the desktop runs it for Super+G): if a game is being
 * played, a panel over it at the top of the screen, as a toast (it never
 * takes the keyboard from the game): the game, how long this time, its
 * achievements; it goes after a few seconds, on a click or on Super+G
 * again. With no game being played, Super+G opens the couch view instead,
 * or closes it if it is open. The overlay registers "@gamebar", the couch
 * view "@gamecouch": that is how a later Super+G finds them (and tells
 * them to close).
 *
 * Drawn with libgfx's own pixel font, large, as the Clock is.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rat.h"
#include "gfx.h"
#include "lgame.h"
#include <rat/pad.h>
#include <rat/window.h>
#include "games.h"

#define BAR_NAME   "@gamebar"
#define COUCH_NAME "@gamecouch"
#define CLOSE_MSG  0x47414D45           /* "GAME": close (Super+G again) */

/* Tell the program that registered `name` to close: 1 if there was one. */
static int close_other(const char *name)
{
    int64_t other = sys_lookup(name);
    if (other < 0)
        return 0;
    struct rat_message m = { .type = CLOSE_MSG };
    sys_send((uint64_t)other, &m);
    return 1;
}

#define BG      0x10141C
#define TILE_BG 0x232A38
#define TILE_ON 0x2E3A50
#define GOLD    0xFFD060
#define TEXT    0xE6E8F0
#define DIM     0x8A92A6

#define TILE   200
#define GAP    28
#define BIG    96                       /* a tile's icon */
#define BADGE  40

static struct gfx_window win;
static int W, H;

static void text_centred(int cx, int y, const char *s, uint32_t color, int scale)
{
    gfx_text(&win, cx - gfx_text_width(&win, s, scale) / 2, y, s, color, scale);
}

static void frame(int x, int y, int w, int h, int t, uint32_t color)
{
    gfx_fill(&win, x, y, w, t, color);
    gfx_fill(&win, x, y + h - t, w, t, color);
    gfx_fill(&win, x, y, t, h, color);
    gfx_fill(&win, x + w - t, y, t, h, color);
}

/* ---- The pad -------------------------------------------------------------- */

static int64_t input = -1;

/* The first pad in the standard layout: its buttons and stick, 0 if none. */
static int read_pad(uint32_t *buttons, int *x, uint8_t *hat)
{
    static struct pad_list l;
    static uint32_t id = 0xFFFFFFFF;
    static unsigned asked;
    if (input < 0 && (input = sys_lookup("input")) < 0)
        return 0;
    if (id == 0xFFFFFFFF || ++asked % 40 == 0) {        /* the list, now and then */
        struct pad_request rq = { .op = PAD_LIST };
        id = 0xFFFFFFFF;
        if (sys_call((uint64_t)input, &rq, sizeof rq, &l, sizeof l) < (int64_t)sizeof(int64_t)
            || l.status < 0)
            return 0;
        for (uint32_t i = 0; i < l.n && i < PADS_MAX; i++)
            if (l.pad[i].flags & PAD_F_STANDARD) {
                id = l.pad[i].id;
                break;
            }
    }
    if (id == 0xFFFFFFFF)
        return 0;
    struct pad_request rq = { .op = PAD_STATE, .id = id };
    struct pad_state s;
    if (sys_call((uint64_t)input, &rq, sizeof rq, &s, sizeof s) < (int64_t)sizeof(int64_t)
        || s.status < 0) {
        id = 0xFFFFFFFF;
        return 0;
    }
    *buttons = s.raw.buttons;
    *x = s.raw.axis[PAD_AXIS_LX];
    *hat = s.raw.hat;
    return 1;
}

/* ---- The couch view -------------------------------------------------------- */

static int sel;
static uint8_t *badges[64];             /* the chosen game's, BADGE x BADGE */
static int nbadges, badges_of = -1;
static long long badges_sig = -1;

static void load_badges(LGame *g, int which)
{
    long long sig = lgame_unlocked_count(g) * 1000 + lgame_count(g);
    if (which == badges_of && sig == badges_sig)
        return;
    for (int i = 0; i < nbadges; i++)
        free(badges[i]);
    nbadges = 0;
    LGameAchievement a;
    for (int i = 0; i < 64 && lgame_get(g, i, &a) == 0; i++)
        badges[nbadges++] = a.hidden && !a.unlocked ? NULL : small_icon(a.icon, BADGE, !a.unlocked);
    badges_of = which;
    badges_sig = sig;
}

static void draw_couch(void)
{
    gfx_fill(&win, 0, 0, W, H, BG);
    gfx_text(&win, 40, 32, _("Games"), GOLD, 4);
    if (ngames == 0) {
        text_centred(W / 2, H / 2 - 8, _("No games are installed."), TEXT, 2);
        text_centred(W / 2, H - 48, _("Esc / B: back"), DIM, 2);
        gfx_show(&win);
        return;
    }
    int total = ngames * TILE + (ngames - 1) * GAP;
    int x0 = total <= W - 80 ? (W - total) / 2 : W / 2 - TILE / 2 - sel * (TILE + GAP);
    int y = H / 2 - TILE / 2 - 60;
    for (int i = 0; i < ngames; i++) {
        int x = x0 + i * (TILE + GAP);
        if (x + TILE < 0 || x > W)
            continue;
        gfx_fill(&win, x, y, TILE, TILE, i == sel ? TILE_ON : TILE_BG);
        if (i == sel)
            frame(x - 6, y - 6, TILE + 12, TILE + 12, 4, GOLD);
        if (games[i].icon)
            gfx_blit(&win, x + (TILE - BIG) / 2, y + 28, BIG, BIG, games[i].icon, BIG, BIG);
        int scale = gfx_text_width(&win, games[i].title, 2) <= TILE - 16 ? 2 : 1;
        text_centred(x + TILE / 2, y + TILE - 44, games[i].title, i == sel ? GOLD : TEXT, scale);
    }

    /* The chosen game: its record, its badges. */
    LGame *g = lgame_open(games[sel].name);
    int iy = y + TILE + 36;
    if (g) {
        char line[200], t[64];
        long long since = 0;
        if (lgame_running(g, &since)) {
            snprintf(line, sizeof line, "%s", _("Playing now"));
        } else {
            duration(t, sizeof t, lgame_time_played(g));
            snprintf(line, sizeof line, _("Played: %s"), t);
        }
        if (lgame_count(g)) {
            size_t n = strlen(line);
            snprintf(line + n, sizeof line - n, "   ");
            n = strlen(line);
            snprintf(line + n, sizeof line - n, _("Achievements: %d of %d"),
                     lgame_unlocked_count(g), lgame_count(g));
        }
        text_centred(W / 2, iy, line, TEXT, 2);
        load_badges(g, sel);
        int fit = (W - 80) / (BADGE + 8), n = nbadges < fit ? nbadges : fit;
        int bx = W / 2 - (n * (BADGE + 8) - 8) / 2;
        for (int i = 0; i < n; i++) {
            int x = bx + i * (BADGE + 8);
            if (badges[i])
                gfx_blit(&win, x, iy + 36, BADGE, BADGE, badges[i], BADGE, BADGE);
            else
                frame(x + 4, iy + 40, BADGE - 8, BADGE - 8, 2, DIM);   /* a hidden one */
        }
        lgame_close(g);
    }
    text_centred(W / 2, H - 48, _("Left/Right: choose    Enter / A: play    Esc / B: back"), DIM, 2);
    gfx_show(&win);
}

static int open_full(void)
{
    if (gfx_screen_size(&W, &H) != 0) {
        W = 1024;
        H = 768 - WIN_STRIP_HEIGHT;
    }
    return gfx_open_plain(&win, 0, WIN_STRIP_HEIGHT, W, H, _("Games"));
}

int couch_main(void)
{
    if (sys_register(COUCH_NAME) < 0)   /* one is open already */
        return 0;
    find_games(BIG);
    if (open_full() != 0) {
        fprintf(stderr, "games: no window\n");
        return 1;
    }
    int focused = 1, launched = -1;
    uint32_t last_buttons = 0;
    int held = 0;                       /* -1 / +1: the direction held, for the repeat */
    uint64_t next_repeat = 0, next_refresh = 0;
    draw_couch();
    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, 50);
        int move = 0, go = 0, quit = 0;
        uint64_t now = sys_clock() / 1000000;
        switch (ev.type) {
        case WIN_EVENT_KEY:
            if (ev.key.pressed) {
                if (ev.key.scancode == 0x4B && ev.key.extended) move = -1;
                else if (ev.key.scancode == 0x4D && ev.key.extended) move = 1;
                else if (ev.key.scancode == 0x1C || ev.key.scancode == 0x39) go = 1;
                else if (ev.key.scancode == 0x01) quit = 1;
            }
            break;
        case WIN_EVENT_MOUSE:
            if (ev.kind == WIN_MOUSE_PRESS && ngames) {
                int total = ngames * TILE + (ngames - 1) * GAP;
                int x0 = total <= W - 80 ? (W - total) / 2 : W / 2 - TILE / 2 - sel * (TILE + GAP);
                int i = (ev.x - x0) / (TILE + GAP);
                if (ev.x >= x0 && i < ngames && (ev.x - x0) % (TILE + GAP) < TILE) {
                    if (i == sel) go = 1;
                    else move = i - sel;
                }
            }
            break;
        case WIN_EVENT_FOCUS:
            focused = ev.focused;
            last_buttons = 0xFFFFFFFF;  /* a button still held from the game does nothing */
            draw_couch();
            break;
        case WIN_EVENT_SCREEN:          /* a new screen mode: the whole of it again */
            gfx_close(&win);
            if (open_full() != 0)
                return 1;
            draw_couch();
            break;
        case GFX_EVENT_MESSAGE:         /* Super+G with no game being played */
            if (ev.message.type == CLOSE_MSG)
                quit = 1;
            break;
        }

        /* The pad: only with the focus, and not while our game runs. */
        uint32_t b;
        int sx;
        uint8_t hat;
        if (focused && read_pad(&b, &sx, &hat)) {
            uint32_t down = last_buttons == 0xFFFFFFFF ? 0 : b & ~last_buttons;
            last_buttons = b;
            if (down & PAD_A) go = 1;
            if (down & (PAD_B | PAD_BACK)) quit = 1;
            int dir = (hat & PAD_HAT_LEFT) || sx < -16000 ? -1 : (hat & PAD_HAT_RIGHT) || sx > 16000 ? 1 : 0;
            if (dir != held) {
                held = dir;
                move = dir;
                next_repeat = now + 400;
            } else if (dir && now >= next_repeat) {
                move = dir;
                next_repeat = now + 180;
            }
        }

        if (quit)
            break;
        if (move && ngames) {
            sel += move;
            if (sel < 0) sel = 0;
            if (sel >= ngames) sel = ngames - 1;
            draw_couch();
        }
        if (go && ngames) {
            LGame *g = lgame_open(games[sel].name);
            int running = g && lgame_running(g, NULL);
            lgame_close(g);
            if (!running && play_game(games[sel].name) == 0)
                launched = sel;
        }
        if (now >= next_refresh) {      /* a game played meanwhile: its record */
            next_refresh = now + 2000;
            if (launched >= 0 || focused)
                draw_couch();
        }
    }
    gfx_close(&win);
    return 0;
}

/* ---- Super+G --------------------------------------------------------------- */

#define PANEL_W 460
#define PANEL_H 170

int overlay_main(void)
{
    if (close_other(BAR_NAME))          /* one is showing: Super+G again closes it */
        return 0;
    find_games(0);
    int which = -1;
    long long since = 0;
    for (int i = 0; i < ngames && which < 0; i++) {
        LGame *g = lgame_open(games[i].name);
        if (g && lgame_running(g, &since))
            which = i;
        lgame_close(g);
    }
    if (which < 0)                      /* nothing being played: the couch view, */
        return close_other(COUCH_NAME) ? 0 : couch_main();   /* or away with it */
    if (sys_register(BAR_NAME) < 0)
        return 0;

    if (gfx_screen_size(&W, &H) != 0) {
        W = 1024;
        H = 768 - WIN_STRIP_HEIGHT;
    }
    W = W > PANEL_W ? W : PANEL_W;
    if (gfx_open_toast(&win, (W - PANEL_W) / 2, WIN_STRIP_HEIGHT + 24, PANEL_W, PANEL_H,
                       "gamebar") != 0)
        return 1;
    W = PANEL_W;
    H = PANEL_H;

    LGame *g = lgame_open(games[which].name);
    gfx_fill(&win, 0, 0, W, H, BG);
    frame(0, 0, W, H, 3, GOLD);
    gfx_text(&win, 20, 18, g ? lgame_title(g) : games[which].title, GOLD, 3);
    char line[160], t[64];
    long long now = (long long)time(NULL);
    duration(t, sizeof t, since > 0 && now > since ? now - since : 0);
    snprintf(line, sizeof line, _("Playing for %s"), t);
    gfx_text(&win, 20, 54, line, TEXT, 2);
    if (g && lgame_count(g)) {
        int n = lgame_count(g), got = lgame_unlocked_count(g);
        snprintf(line, sizeof line, _("Achievements: %d of %d"), got, n);
        gfx_text(&win, 20, 80, line, TEXT, 2);
        gfx_fill(&win, 20, 102, W - 40, 8, TILE_BG);
        gfx_fill(&win, 20, 102, (W - 40) * got / n, 8, GOLD);
        /* The last one unlocked, with its badge. */
        LGameAchievement a, best = { 0 };
        for (int i = 0; lgame_get(g, i, &a) == 0; i++)
            if (a.unlocked > best.unlocked)
                best = a;
        if (best.unlocked) {
            uint8_t *icon = small_icon(best.icon, BADGE, 0);
            if (icon) {
                gfx_blit(&win, 20, 120, BADGE, BADGE, icon, BADGE, BADGE);
                free(icon);
            }
            snprintf(line, sizeof line, _("Latest: %s"), best.title);
            gfx_text(&win, 20 + BADGE + 12, 132, line, DIM, 2);
        }
    } else {
        gfx_text(&win, 20, 84, _("Super+G again: close"), DIM, 2);
    }
    lgame_close(g);
    gfx_show(&win);

    uint64_t until = sys_clock() / 1000000 + 6000;
    for (;;) {
        uint64_t now_ms = sys_clock() / 1000000;
        if (now_ms >= until)
            break;
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, until - now_ms);
        if ((ev.type == GFX_EVENT_MESSAGE && ev.message.type == CLOSE_MSG)
            || (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS))
            break;
    }
    gfx_close(&win);
    return 0;
}
