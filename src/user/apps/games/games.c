/*
 * games - the Games app: the installed games and the player's record of each.
 *
 * A game is a pack whose manifest says "game": true (docs/manifest.md). On
 * the left, the games with the time played; on the right, the chosen one:
 * time played, how many times, when last (or that it is running now), its
 * achievements (libgame: docs/games.md) with their badges, and Play, which
 * starts it as the desktop does (applaunch). Locked achievements show
 * their progress; hidden ones keep their secret until they are unlocked.
 *
 * The record changes while a game runs (applaunch writes the sessions,
 * the game its achievements), so it is read again every two seconds, and
 * the lists are only refilled when something in them changed.
 *
 * Settings... and Graphics... choose the post-processing effects for
 * every game and for the chosen one (postdlg.c).
 *
 *   games [name]      (a name: that game chosen at the start)
 *   games --couch     the couch view: full screen, for a game pad (couch.c)
 *   games --overlay   what Super+G shows: the game being played, or else
 *                     the couch view (couch.c)
 *   games --graphics [name]   the window with the graphics effects dialog
 *                     open on it: every game's, or that game's own
 */
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "rat.h"
#include <rat/reg.h>
#include "cJSON.h"
#include "image.h"
#include "lgame.h"
#include "mgf.h"
#include "games.h"

extern char **environ;

#define ICON      16                    /* a list row's icon */

struct game games[MAX_GAMES];
int ngames;

static MgfWidget *win, *list, *box, *played, *times, *last, *count, *bar;
static MgfWidget *achs, *badge, *about, *play, *graphics;
static int shown = -1;                  /* the game on the right (index in games) */
static long long shown_sig = -1;        /* what its achievements list was made from */
static uint8_t **ach_icons;             /* that list's icons */
static int ach_icon_count;

/* ---- Pictures ------------------------------------------------------------ */

/* An image file, scaled (box filter) to size x size RGBA; grey: locked.
   NULL if it does not load. */
uint8_t *small_icon(const char *path, int size, int grey)
{
    int err;
    struct image *img = path[0] ? image_load(path, &err) : NULL;
    if (!img)
        return NULL;
    uint8_t *out = malloc((size_t)size * size * 4);
    if (!out) {
        image_free(img);
        return NULL;
    }
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int x0 = x * img->width / size, x1 = (x + 1) * img->width / size;
            int y0 = y * img->height / size, y1 = (y + 1) * img->height / size;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            unsigned sum[4] = { 0, 0, 0, 0 }, n = 0;
            for (int sy = y0; sy < y1; sy++)
                for (int sx = x0; sx < x1; sx++) {
                    const uint8_t *p = img->pixels + ((size_t)sy * img->width + sx) * 4;
                    unsigned a = p[3];
                    sum[0] += p[0] * a; sum[1] += p[1] * a; sum[2] += p[2] * a; sum[3] += a;
                    n++;
                }
            uint8_t *o = out + ((size_t)y * size + x) * 4;
            for (int k = 0; k < 3; k++)
                o[k] = (uint8_t)(sum[3] ? sum[k] / sum[3] : 0);
            o[3] = (uint8_t)(sum[3] / n);
            if (grey) {                 /* a locked one: grey and faint */
                uint8_t l = (uint8_t)((o[0] * 3 + o[1] * 6 + o[2]) / 10);
                o[0] = o[1] = o[2] = l;
                o[3] = (uint8_t)(o[3] / 2);
            }
        }
    image_free(img);
    return out;
}

/* ---- The games ----------------------------------------------------------- */

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = malloc(64 * 1024 + 1);
    size_t n = buf ? fread(buf, 1, 64 * 1024, f) : 0;
    fclose(f);
    if (buf)
        buf[n] = '\0';
    return buf;
}

static int by_title(const void *a, const void *b)
{
    return mgf_compare_natural(((const struct game *)a)->title, ((const struct game *)b)->title);
}

/* The installed packs (regd's list, as the App Manager has it) whose
   manifest says "game": true. */
void find_games(int icon_size)
{
    for (int i = 0; i < ngames; i++)       /* asked again: a fresh list */
        free(games[i].icon);
    ngames = 0;
    int64_t regd = -1;
    for (int i = 0; i < 300 && regd < 0; i++) {
        regd = sys_lookup("regd");
        if (regd < 0)
            sys_sleep(10);
    }
    for (uint32_t i = 0; regd >= 0 && ngames < MAX_GAMES; i++) {
        struct reg_request rq;
        struct reg_reply rp;
        memset(&rq, 0, sizeof rq);
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
            break;
        const struct reg_entry *r = &rp.entry;
        char path[REG_PATH_MAX + 32];
        snprintf(path, sizeof path, "%s/manifest.json", r->mount);
        char *text = read_text(path);
        cJSON *m = text ? cJSON_Parse(text) : NULL;
        free(text);
        if (m && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "game"))) {
            LGame *g = lgame_open(r->name);
            struct game *e = &games[ngames++];
            snprintf(e->name, sizeof e->name, "%.31s", r->name);
            snprintf(e->title, sizeof e->title, "%.95s", g ? lgame_title(g) : r->name);
            snprintf(path, sizeof path, "/usr/share/icons/%.31s.bmp", r->name);
            e->icon = icon_size > 0 ? small_icon(path, icon_size, 0) : NULL;
            lgame_close(g);
        }
        cJSON_Delete(m);
    }
    qsort(games, (size_t)ngames, sizeof games[0], by_title);
}

/* ---- Words ---------------------------------------------------------------- */

void duration(char *out, size_t size, long long seconds)
{
    long long min = seconds / 60;
    if (seconds <= 0)
        snprintf(out, size, "%s", _("not yet"));
    else if (min < 1)
        snprintf(out, size, "%s", _("less than a minute"));
    else if (min < 60)
        snprintf(out, size, _("%lld min"), min);
    else
        snprintf(out, size, _("%lld h %02lld min"), min / 60, min % 60);
}

static void when(char *out, size_t size, long long t)
{
    time_t tt = (time_t)t;
    struct tm *tm = localtime(&tt);
    if (!tm || !strftime(out, size, "%Y-%m-%d %H:%M", tm))
        snprintf(out, size, "?");
}

/* ---- The right side ------------------------------------------------------- */

static void show_achievement(void);

/* Fill the achievements list (only when what it shows changed). */
static void fill_achievements(LGame *g)
{
    int n = lgame_count(g);
    long long sig = n;
    LGameAchievement a;
    for (int i = 0; i < n && lgame_get(g, i, &a) == 0; i++)
        sig = sig * 31 + a.progress + (a.unlocked ? 1000003 : 0) + i;
    if (sig == shown_sig)
        return;
    shown_sig = sig;
    int keep = mgf_list_current(achs);
    mgf_list_clear(achs);
    for (int i = 0; i < ach_icon_count; i++)
        free(ach_icons[i]);
    free(ach_icons);
    ach_icons = calloc((size_t)(n ? n : 1), sizeof *ach_icons);
    ach_icon_count = ach_icons ? n : 0;
    for (int i = 0; i < n && lgame_get(g, i, &a) == 0; i++) {
        int secret = a.hidden && !a.unlocked;
        int row = mgf_list_add(achs, secret ? _("Hidden achievement") : a.title);
        char state[64];
        if (a.unlocked)
            when(state, sizeof state, a.unlocked);
        else if (a.goal)
            snprintf(state, sizeof state, "%d / %d", a.progress, a.goal);
        else
            snprintf(state, sizeof state, "%s", _("locked"));
        mgf_list_set_cell(achs, row, 1, state);
        if (ach_icons && !secret) {
            ach_icons[i] = small_icon(a.icon, ICON, !a.unlocked);
            if (ach_icons[i])
                mgf_list_set_icon(achs, row, ach_icons[i], ICON, ICON);
        }
    }
    mgf_set_visible(achs, n > 0);
    if (n > 0)
        mgf_list_set_current(achs, keep >= 0 && keep < n ? keep : 0);
    show_achievement();
}

/* The chosen achievement, large, under the list. */
static void show_achievement(void)
{
    int i = mgf_list_current(achs);
    LGame *g = shown >= 0 ? lgame_open(games[shown].name) : NULL;
    LGameAchievement a;
    if (!g || i < 0 || lgame_get(g, i, &a) != 0) {
        mgf_image_set(badge, NULL);
        mgf_set_text(about, "");
        lgame_close(g);
        return;
    }
    char text[700], state[96];
    int secret = a.hidden && !a.unlocked;
    if (a.unlocked) {
        char t[48];
        when(t, sizeof t, a.unlocked);
        snprintf(state, sizeof state, _("Unlocked %s"), t);
    } else if (a.goal) {
        snprintf(state, sizeof state, _("Locked: %d of %d"), a.progress, a.goal);
    } else {
        snprintf(state, sizeof state, "%s", _("Locked"));
    }
    snprintf(text, sizeof text, "%s\n%s\n%s", secret ? _("Hidden achievement") : a.title,
             secret ? _("Keep playing to find out.") : a.description, state);
    mgf_set_text(about, text);
    mgf_image_set(badge, secret || !a.icon[0] ? NULL : a.icon);
    lgame_close(g);
}

/* The chosen game's record, read again. */
static void show_game(void)
{
    int i = mgf_list_current(list);
    if (i < 0 || i >= ngames) {
        mgf_set_visible(box, 0);
        return;
    }
    if (i != shown) {
        shown = i;
        shown_sig = -1;
    }
    mgf_set_visible(box, 1);
    LGame *g = lgame_open(games[i].name);
    if (!g)
        return;
    mgf_set_text(box, lgame_title(g));
    char buf[96];
    duration(buf, sizeof buf, lgame_time_played(g));
    mgf_set_text(played, buf);
    snprintf(buf, sizeof buf, ngettext("%d time", "%d times", lgame_times_played(g)),
             lgame_times_played(g));
    mgf_set_text(times, buf);
    long long since = 0;
    int running = lgame_running(g, &since);
    if (running)
        snprintf(buf, sizeof buf, "%s", _("playing now"));
    else if (lgame_last_played(g))
        when(buf, sizeof buf, lgame_last_played(g));
    else
        snprintf(buf, sizeof buf, "%s", _("never"));
    mgf_set_text(last, buf);
    int n = lgame_count(g), got = lgame_unlocked_count(g);
    if (n) {
        snprintf(buf, sizeof buf, _("%d of %d"), got, n);
        mgf_set_range(bar, 0, n);
        mgf_set_value(bar, got);
    } else {
        snprintf(buf, sizeof buf, "%s", _("none"));
    }
    mgf_set_text(count, buf);
    mgf_set_visible(bar, n > 0);
    mgf_set_enabled(play, !running);
    fill_achievements(g);
    lgame_close(g);
}

/* The time played in the games list. */
static void fill_times(void)
{
    for (int i = 0; i < ngames; i++) {
        LGame *g = lgame_open(games[i].name);
        char buf[64] = "";
        if (g) {
            if (lgame_running(g, NULL))
                snprintf(buf, sizeof buf, "%s", _("playing"));
            else if (lgame_time_played(g) > 0)
                duration(buf, sizeof buf, lgame_time_played(g));
        }
        if (strcmp(mgf_list_cell(list, i, 1), buf))
            mgf_list_set_cell(list, i, 1, buf);
        lgame_close(g);
    }
}

/* ---- Events ------------------------------------------------------------- */

static void on_game(MgfWidget *w, void *data) { (void)w; (void)data; show_game(); }
static void on_achievement(MgfWidget *w, void *data) { (void)w; (void)data; show_achievement(); }

int play_game(const char *name)
{
    /* A double click is two: until applaunch has written that the game runs,
       only we know. */
    static char last_name[64];
    static int64_t last_time;
    int64_t now = sys_clock();
    if (!strcmp(name, last_name) && now - last_time < 2000000000LL)
        return 0;
    char *argv[] = { "applaunch", (char *)name, NULL };
    pid_t pid;
    int err = posix_spawnp(&pid, "applaunch", NULL, NULL, argv, environ);
    if (err == 0) {
        sys_detach((uint64_t)pid);
        snprintf(last_name, sizeof last_name, "%s", name);
        last_time = now;
    }
    return err;
}

static void on_play(MgfWidget *w, void *data)
{
    (void)w; (void)data;
    if (shown < 0)
        return;
    LGame *g = lgame_open(games[shown].name);   /* (the list's double click comes here too) */
    int running = g && lgame_running(g, NULL);
    lgame_close(g);
    if (running)
        return;
    int err = play_game(games[shown].name);
    if (err) {
        char msg[200];
        snprintf(msg, sizeof msg, _("Could not start %s: %s."), games[shown].title, strerror(err));
        mgf_message(win, "error", "ok", msg);
        return;
    }
    mgf_set_enabled(play, 0);           /* until the record says it ended */
}

/* The couch view, for a pad from across the room: games --couch. */
static void on_settings(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    post_dialog(win, NULL, NULL);
}

static void on_graphics(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    int i = mgf_list_current(list);
    if (i >= 0 && i < ngames)
        post_dialog(win, games[i].name, games[i].title);
}

static void on_couch(MgfWidget *w, void *data)
{
    (void)w; (void)data;
    char *argv[] = { "games", "--couch", NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "games", NULL, NULL, argv, environ) == 0)
        sys_detach((uint64_t)pid);
}

static void tick(void *data)
{
    (void)data;
    fill_times();
    show_game();
}

int main(int argc, char **argv)
{
    textdomain("games");
    if (argc > 1 && !strcmp(argv[1], "--couch"))
        return couch_main();
    if (argc > 1 && !strcmp(argv[1], "--overlay"))
        return overlay_main();
    const char *graphics_for = NULL;
    int graphics_dialog = 0;
    if (argc > 1 && !strcmp(argv[1], "--graphics")) {
        graphics_dialog = 1;
        graphics_for = argc > 2 ? argv[2] : NULL;
        argc = 1;                       /* not a game to choose */
    }
    mgf_init(argc, argv);
    find_games(ICON);
    win = mgf_window(_("Games"), 720, 460, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "games: no window\n");
        return 1;
    }
    MgfWidget *row = mgf_hbox(win);
    list = mgf_listview(row);
    mgf_set_stretch(list, 2);
    mgf_list_add_column(list, _("Game"), -1);
    mgf_list_add_column(list, _("Played"), 110);
    for (int i = 0; i < ngames; i++) {
        mgf_list_add(list, games[i].title);
        if (games[i].icon)
            mgf_list_set_icon(list, i, games[i].icon, ICON, ICON);
    }

    MgfWidget *right = mgf_vbox(row);
    mgf_set_stretch(right, 3);
    box = mgf_groupbox(right, "");
    MgfWidget *form = mgf_form(box);
    played = mgf_label(form, "");
    times = mgf_label(form, "");
    last = mgf_label(form, "");
    mgf_form_row(form, _("Time played:"), played);
    mgf_form_row(form, _("Played:"), times);
    mgf_form_row(form, _("Last played:"), last);
    MgfWidget *ach_row = mgf_hbox(form);
    mgf_set_margins(ach_row, 0);
    count = mgf_label(ach_row, "");
    bar = mgf_progress(ach_row, 1);
    mgf_set_stretch(bar, 1);
    mgf_form_row(form, _("Achievements:"), ach_row);

    achs = mgf_listview(box);
    mgf_set_stretch(achs, 1);
    mgf_list_add_column(achs, _("Achievement"), -1);
    mgf_list_add_column(achs, _("Unlocked"), 150);
    MgfWidget *detail = mgf_hbox(box);
    mgf_set_margins(detail, 0);
    badge = mgf_image(detail, NULL);
    mgf_set_size_hint(badge, 68, 68);
    about = mgf_label(detail, "");
    mgf_label_set_wrap(about, 4);
    mgf_set_stretch(about, 1);

    MgfWidget *buttons = mgf_hbox(right);
    mgf_set_margins(buttons, 0);
    MgfWidget *couch = mgf_button(buttons, _("Full screen"));
    MgfWidget *settings = mgf_button(buttons, _("Settings..."));
    mgf_spacer(buttons);
    graphics = mgf_button(buttons, _("Graphics..."));
    play = mgf_button(buttons, _("Play"));
    mgf_button_set_default(play, 1);

    if (ngames == 0) {
        mgf_set_visible(box, 0);
        mgf_set_enabled(play, 0);
        mgf_set_enabled(graphics, 0);
        mgf_list_add(list, _("No games are installed."));
        mgf_set_enabled(list, 0);
    }

    mgf_on(list, MGF_CHANGED, on_game, NULL);
    mgf_on(list, MGF_ACTIVATED, on_play, NULL);
    mgf_on(achs, MGF_CHANGED, on_achievement, NULL);
    mgf_on(play, MGF_CLICKED, on_play, NULL);
    mgf_on(couch, MGF_CLICKED, on_couch, NULL);
    mgf_on(settings, MGF_CLICKED, on_settings, NULL);
    mgf_on(graphics, MGF_CLICKED, on_graphics, NULL);
    mgf_timer(2000, 1, tick, NULL);

    int first = 0;
    for (int i = 0; argc > 1 && i < ngames; i++)
        if (!strcmp(games[i].name, argv[1]))
            first = i;
    fill_times();
    if (ngames) {
        mgf_list_set_current(list, first);
        show_game();
    }
    mgf_set_focus(list);
    if (graphics_dialog) {
        int g = -1;
        for (int i = 0; graphics_for && i < ngames; i++)
            if (!strcmp(games[i].name, graphics_for))
                g = i;
        if (graphics_for && g < 0) {
            fprintf(stderr, "games: no game called %s\n", graphics_for);
            return 1;
        }
        if (g >= 0) {
            mgf_list_set_current(list, g);
            show_game();
        }
        mgf_process(0);                 /* the window painted, under the dialog */
        post_dialog(win, g >= 0 ? games[g].name : NULL, g >= 0 ? games[g].title : NULL);
    }
    return mgf_run();
}
