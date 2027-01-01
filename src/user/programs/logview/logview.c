/*
 * logview - the kernel journal in a window, following new lines.
 *
 * The log is read with sys_klog_read, the same as the text-mode journal.
 * The window shows the last ROWS lines: text goes into a ring of rows
 * (long lines wrap), so feeding it the whole log leaves exactly the end
 * on screen. Every 250 ms (or after a window event) it checks for new
 * text, and redraws only if there was some.
 *
 * Its colours are the theme's log_* colours. It is started by init, as
 * root, before anyone logs in, so the theme is root's (/.config/appearance)
 * until a session starts: then WIN_EVENT_LOOK brings the session's theme.
 */

#include "rat.h"
#include "gfx.h"
#include "fs.h"
#include "appearance.h"
#include "theme.h"
#include "userdir.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define SCALE   2
#define CHAR_W  (4 * SCALE)
#define LINE_H  (8 * SCALE + 2)
#define COLS    86
#define ROWS    18
#define MARGIN  6
#define WIDTH   (COLS * CHAR_W + 2 * MARGIN)
#define HEIGHT  (ROWS * LINE_H + 2 * MARGIN)

static uint32_t c_background, c_text, c_program, c_notice;    /* from the theme */

static struct gfx_window win;
static struct theme theme;         /* static: it is big */
static char rows[ROWS][COLS + 1];
static int newest;                  /* the row being written */
static int col;

static void new_row(void)
{
    newest = (newest + 1) % ROWS;
    col = 0;
    rows[newest][0] = 0;
}

static void put(char c)
{
    if (c == '\r')
        return;
    if (c == '\n') {
        new_row();
        return;
    }
    if (col == COLS)
        new_row();                  /* wrap */
    rows[newest][col++] = c;
    rows[newest][col] = 0;
}

static void put_string(const char *s)
{
    while (*s)
        put(*s++);
}

static void draw(void)
{
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, c_background);
    for (int i = 0; i < ROWS; i++) {
        const char *r = rows[(newest + 1 + i) % ROWS];     /* oldest first */
        uint32_t color = r[0] == ' ' && r[2] == '[' ? c_program : r[0] == '[' ? c_notice : c_text;
        gfx_text(&win, MARGIN, MARGIN + i * LINE_H, r, color, SCALE);
    }
}

/* Read everything new since *offset; returns 1 if there was any. */
static int read_new(uint64_t *offset)
{
    int got = 0;
    for (;;) {
        char buf[512];
        struct rat_klog_read req = { .offset = *offset, .buffer = (uint64_t)buf,
                                     .length = sizeof(buf) };
        int64_t n = sys_klog_read(&req);
        if (n <= 0)
            return got;
        if (req.lost) {
            char note[64];
            rat_snprintf(note, sizeof(note), "\n[... %lu bytes lost ...]\n", req.lost);
            put_string(note);
        }
        for (int64_t i = 0; i < n; i++)
            put(buf[i]);
        *offset = req.next_offset;
        got = 1;
    }
}

/* The theme's colours: the theme `codename` (from WIN_EVENT_LOOK), or with
   NULL the one in the appearance file (the built-in ones if none). */
static void load_colors(const char *codename)
{
    struct appearance look;
    appearance_defaults(&look);
    char home[256], path[FS_PATH_MAX];
    if (!codename && user_home(home, sizeof home)) {
        rat_snprintf(path, sizeof path, "%s/.config/appearance", home);
        appearance_load(path, &look);
    }
    theme_open(&theme, codename ? codename : look.theme_name);
    c_background = theme_color(&theme, THEME_C_LOG_BACKGROUND);
    c_text = theme_color(&theme, THEME_C_LOG_TEXT);
    c_program = theme_color(&theme, THEME_C_LOG_PROGRAM);
    c_notice = theme_color(&theme, THEME_C_LOG_NOTICE);
}

int main(void)
{
    textdomain("logview");
    load_colors(NULL);
    if (gfx_open_at(&win, 24, 768 - HEIGHT - 48, WIDTH, HEIGHT, _("Kernel journal")) < 0)
        return 1;

    uint64_t offset = 0;
    read_new(&offset);
    draw();
    gfx_show(&win);

    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, 250);
        if (ev.type == WIN_EVENT_CLOSE) {
            gfx_close(&win);
            return 0;
        }
        if (ev.type == WIN_EVENT_LOOK) {        /* the session's theme changed */
            load_colors(ev.theme);
            read_new(&offset);
            draw();
            gfx_show(&win);
        } else if (read_new(&offset)) {
            draw();
            gfx_show(&win);
        }
    }
}
