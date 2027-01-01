/*
 * terminal - a terminal window: the master end of a pseudo-terminal.
 *
 *   keys  --> bytes (Enter = \r, Backspace = 0x7F, arrows = ESC [ A ...)
 *         --> pty master --> line discipline --> the program's stdin
 *   the program's stdout --> pty --> master --> the parser below
 *         --> a grid of character cells --> pixels
 *
 * The parser understands the common ANSI (ECMA-48) sequences: cursor
 * movement and positioning, clearing the screen or a line, colours and
 * inverse (SGR), saving the cursor, hiding it. A program may ask for
 * keys with their modifiers (ESC [ ? 2027 h, below); without that it gets
 * plain arrows, as programs that know no more expect. Lines that scroll off the
 * top are kept (HISTORY of them): Shift+PgUp / Shift+PgDn, or the mouse
 * wheel, look back.
 *
 * The window can be maximised: the grid then takes as many columns and rows
 * as fit, and the pty is told the new size (TIOCGWINSZ), so a full-screen
 * program can lay itself out again. Lines are not re-wrapped: a narrower
 * grid cuts them, a wider one shows blank cells to the right.
 *
 * Copy and paste: the mouse selects (a drag; a double press takes a word, a
 * triple one the line), Ctrl+Shift+C copies, Ctrl+Shift+V pastes. A line that wrapped at the edge is copied as
 * one. A paste is typed text: line ends become Enter, and other control
 * characters are left out, so that no text can press Ctrl+C or Escape. A
 * program that asked for it (ESC [ ? 2004 h) gets the paste between
 * ESC [ 200 ~ and ESC [ 201 ~.
 *
 * A program that says it holds unsaved text (ESC [ ? 2028 h, l when it is
 * saved) is not closed with the window without a question.
 *
 * We do not poll: the pty service sends us PTY_MSG_OUTPUT when output
 * arrives, and gfx_wait wakes for it as for a key.
 *
 * It runs as whoever init started it as (/kernel/launch.list: "as rat"),
 * and so does the program it runs.
 *
 *   terminal                                  a shell (/bin/sh)
 *   terminal [-T title] <program> [args...]   run that program instead
 *
 * The second form is how applaunch runs a terminal app (a lua-app pack with
 * "terminal": true): the window is titled for the app, and closes by itself
 * when the program exits with code 0. On an error code it stays open, so the
 * message is not lost.
 */

#include "rat.h"
#include "fs.h"
#include "gfx.h"
#include "utf8.h"
#include "pty_client.h"
#include "clip.h"
#include "appearance.h"
#include "theme.h"
#include "userdir.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define PROGRAM "/bin/sh"

#define COLS    80                  /* the size it opens at */
#define ROWS    25
#define MAX_COLS 320                /* the largest grid: a 2560x1600 screen */
#define MAX_ROWS 100
#define HISTORY 200
#define TOTAL   (HISTORY + MAX_ROWS)
#define CELL_W  8
#define CELL_H  16
#define PAD     4

/* The grid's size now: COLS x ROWS until the window is resized. */
static int cols = COLS, rows = ROWS;
#define WIDTH   (cols * CELL_W + 2 * PAD)
#define HEIGHT  (rows * CELL_H + 2 * PAD)

/* Colour slots: the 16 ANSI colours, then the default text and background
   and the cursor -- their own slots, so a light theme can have a paper
   background without making ANSI black (30m) vanish into it. */
#define DEFAULT_FG 16
#define DEFAULT_BG 17
#define CURSOR     18
#define NCOLORS    19

/* Set from the user's theme file by load_theme(); these are the built-in
   ones (Light's and Dark's), for when there is none. */
static uint32_t palette[NCOLORS] = {
    0x101418, 0xC0392B, 0x27AE60, 0xC9A227, 0x2E6DB4, 0x8E44AD, 0x16A0A0, 0xC8C8C8,
    0x5A6270, 0xFF6B5B, 0x5BE38A, 0xFFD75F, 0x6FA8FF, 0xD08CFF, 0x5FE0E0, 0xFFFFFF,
    0xC8C8C8, 0x101418, 0xFFFFFF,
};

struct cell {
    uint16_t ch;                        /* a character (code point); the fonts'
                                           all lie below U+10000 */
    uint8_t fg, bg;
};

static struct gfx_window win;
static struct gfx_font termfont;        /* a chosen font, once Ctrl-Shift-F picks one */

/* Bitmap fonts draw at scale 2 (font4x8's 4x8 cell -> 8x16). A grayscale font
   is pre-rasterized at the cell's pixel size, so it draws at scale 1. */
static int cell_scale(void) { return (win.font && win.font->mode == GFX_FONT_GRAY) ? 1 : 2; }

/* Does a grayscale font suit the grid? Each character is drawn in a cell of
   its own, whatever the font's widths are, so a proportional font would leave
   gaps at its narrow letters and run its wide ones together. The ASCII
   characters must all be equally wide, about a cell, and their ink must stay
   in the cell (a pixel over is only smoothing). The ink also finds a
   proportional font that was baked with one width for all. */
static int fits_cell(const struct gfx_font *f)
{
    int advance = f->glyph['A' - 32].advance;
    if (advance < CELL_W - 1 || advance > CELL_W + 1)
        return 0;
    for (int i = 0; i < 95; i++) {      /* space to ~: the charset's first */
        const struct gfx_glyph *g = &f->glyph[i];
        if (g->advance != advance)
            return 0;
        if (g->w && (g->xoff < -1 || g->xoff + g->w > CELL_W + 1))
            return 0;
        int top = f->ascent + g->yoff;
        if (g->h && (top < -1 || top + g->h > CELL_H + 1))
            return 0;
    }
    return 1;
}

/* Load `path` into termfont and make it the window font, but only if it fits
   the 8x16 cell: a 4x8 bitmap (scale 2) or a grayscale font of that width.
   Returns 1 if applied. If not, the window has the built-in font, as termfont
   was overwritten. gfx_font is large -- hence the static termfont. */
static int term_set_font(const char *path)
{
    int ok = gfx_load_font(path, &termfont) == 0 &&
             ((termfont.mode == GFX_FONT_MONO && termfont.width == 4 &&
               termfont.height == 8) ||
              (termfont.mode == GFX_FONT_GRAY && fits_cell(&termfont)));
    gfx_set_font(&win, ok ? &termfont : NULL);
    return ok;
}

/* The font of the user's look: the desktop's font if it fits the cell. Most
   do not, being proportional: then the system's smooth fixed-width one. No
   font in the look means the built-in one. */
#define FIXED_FONT "/usr/share/font/DejaVuSansMono.rfn2"

static void use_look_font(const struct appearance *look)
{
    if (!look->font[0])
        gfx_set_font(&win, NULL);
    else if (!term_set_font(look->font))
        term_set_font(FIXED_FONT);
}

/* At startup, adopt the user's look from ~/.config/appearance: the colours
   of their theme (/usr/share/theme; the built-in ones if it can't be read)
   and the system default font (use_look_font). Later, WIN_EVENT_LOOK names
   the session's new theme (`codename`; NULL: the file's), and the font is
   read again: Appearance saves every font under the same name. A font picked
   in this window (Ctrl-Shift-F) stays. */
static struct theme theme;              /* static: it holds its icon memory */
static struct appearance look_font;     /* the look last read, for its font */
static int font_picked;                 /* Ctrl-Shift-F chose this window's font */

static void load_look(const char *codename)
{
    struct appearance look;
    appearance_defaults(&look);
    char home[256], path[FS_PATH_MAX];
    int have = 0;
    if (user_home(home, sizeof home)) {
        rat_snprintf(path, sizeof path, "%s/.config/appearance", home);
        have = appearance_load(path, &look) == 0;
    }
    theme_open(&theme, codename ? codename : look.theme_name);
    for (int i = 0; i < 16; i++)
        palette[i] = theme_color(&theme, THEME_C_TERM_0 + i);
    palette[DEFAULT_FG] = theme_color(&theme, THEME_C_TERM_TEXT);
    palette[DEFAULT_BG] = theme_color(&theme, THEME_C_TERM_BACKGROUND);
    palette[CURSOR] = theme_color(&theme, THEME_C_TERM_CURSOR);
    look_font = look;
    if (!have)
        look_font.font[0] = '\0';
    if (!font_picked)
        use_look_font(&look_font);
}

/* The lines, a ring: screen row r is line (head + r) % TOTAL; the `history`
   lines before head are what scrolled away (at most TOTAL - rows). */
static struct cell lines[TOTAL][MAX_COLS];
static int head, history;
static int view;                    /* lines scrolled back (0: the screen) */
static int dirty[MAX_ROWS];
static uint16_t wrapped[TOTAL];     /* the line went on in the next one: its width then */

/* The selection: two places, each a line and a column (between cells, 0 to
   cols). Lines are numbered from the first ever shown, so they keep their
   numbers while the screen scrolls: `base` is the top screen row's. */
struct place { int64_t line; int col; };
static int64_t base;
static struct place sel_from, sel_to;   /* where it began, where the mouse is */
static int selecting;               /* the button is down */
static char note[96];               /* said in the corner until the next key */

/* The cursor and the current attributes. */
static int cx, cy, saved_x, saved_y;
static int wrap_pending;            /* the last column was written: wrap on the next */
static int cursor_visible = 1, drawn_cx = -1, drawn_cy = -1;
static int ext_keys;            /* ESC [ ? 2027 h: send modifiers and F-keys */
static int unsaved;             /* ESC [ ? 2028 h: the program holds text that is not saved */
static int bracketed;           /* ESC [ ? 2004 h: mark where a paste begins and ends */
static uint8_t fg = DEFAULT_FG, bg = DEFAULT_BG;
static int bold, inverse;

/* The escape-sequence parser. */
static enum { NORMAL, ESCAPE, CSI } state;
static int params[8], nparams, private_mark;

static uint32_t master, slave;
static int64_t child = -1, pty_pid = -1;
static int ended;
static int64_t end_code = -1;               /* the program's exit code, once ended */

/* What to run: the shell, or a program given on our command line. */
static const char *program = PROGRAM;
static char **prog_args;                    /* its arguments after argv[0] */
static int prog_nargs;
static int own_program;                     /* given one: close when it ends */

/* ------------------------------------------------------------------------ */
/* The grid                                                                 */
/* ------------------------------------------------------------------------ */

static struct cell *row(int r)
{
    return lines[(head + r) % TOTAL];
}

static int same_place(struct place a, struct place b)
{
    return a.line == b.line && a.col == b.col;
}

/* The selection in order, first place to last. */
static void sel_range(struct place *lo, struct place *hi)
{
    int fwd = sel_from.line < sel_to.line ||
              (sel_from.line == sel_to.line && sel_from.col <= sel_to.col);
    *lo = fwd ? sel_from : sel_to;
    *hi = fwd ? sel_to : sel_from;
}

static void redraw_all(void)
{
    for (int r = 0; r < rows; r++)
        dirty[r] = 1;
}

static void unselect(void)
{
    if (!same_place(sel_from, sel_to))
        redraw_all();
    sel_from = sel_to = (struct place){ 0, 0 };
    selecting = 0;
}

/* Screen row r is written to: a selection there no longer says what it did. */
static void touch(int r)
{
    struct place lo, hi;
    sel_range(&lo, &hi);
    if (!same_place(lo, hi) && base + r >= lo.line && base + r <= hi.line)
        unselect();
}

static struct cell blank(void)
{
    return (struct cell){ ' ', fg, inverse ? fg : bg };
}

static void clear_cells(int r, int from, int to)
{
    struct cell *line = row(r);
    touch(r);
    if (to >= cols)
        wrapped[(head + r) % TOTAL] = 0;
    for (int c = from; c < to; c++)
        line[c] = blank();
    dirty[r] = 1;
}

/* The top line goes into the history; a blank one appears at the bottom. */
static void scroll_up(void)
{
    head = (head + 1) % TOTAL;
    base++;
    if (history < TOTAL - rows)
        history++;
    clear_cells(rows - 1, 0, cols);
    if (view && view < history)
        view++;                     /* someone looking back keeps their place */
    redraw_all();
}

static void line_feed(void)
{
    if (cy == rows - 1)
        scroll_up();
    else
        cy++;
}

static void put_char(uint32_t cp)
{
    uint16_t ch = cp > 0xFFFF ? 0xFFFD : (uint16_t)cp;
    if (wrap_pending) {
        wrap_pending = 0;
        cx = 0;
        wrapped[(head + cy) % TOTAL] = (uint16_t)cols;
        line_feed();
    }
    touch(cy);
    uint8_t f = fg, b = bg;
    if (bold && f < 8)
        f += 8;                     /* bold: the bright colour */
    else if (bold && f == DEFAULT_FG)
        f = 15;                     /* bold default text: bright white (the theme's) */
    if (inverse) {
        uint8_t t = f;
        f = b;
        b = t;
    }
    row(cy)[cx] = (struct cell){ ch, f, b };
    dirty[cy] = 1;
    if (cx == cols - 1)
        wrap_pending = 1;
    else
        cx++;
}

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void move_to(int x, int y)
{
    cx = clamp(x, 0, cols - 1);
    cy = clamp(y, 0, rows - 1);
    wrap_pending = 0;
}

/* ------------------------------------------------------------------------ */
/* Escape sequences                                                         */
/* ------------------------------------------------------------------------ */

static int param(int i, int fallback)
{
    return i < nparams && params[i] > 0 ? params[i] : fallback;
}

static void select_graphic_rendition(void)
{
    if (nparams == 0)
        nparams = 1, params[0] = 0;
    for (int i = 0; i < nparams; i++) {
        int p = params[i];
        if (p == 0) {
            fg = DEFAULT_FG;
            bg = DEFAULT_BG;
            bold = inverse = 0;
        } else if (p == 1) {
            bold = 1;
        } else if (p == 22) {
            bold = 0;
        } else if (p == 7) {
            inverse = 1;
        } else if (p == 27) {
            inverse = 0;
        } else if (p >= 30 && p <= 37) {
            fg = (uint8_t)(p - 30);
        } else if (p >= 90 && p <= 97) {
            fg = (uint8_t)(p - 90 + 8);
        } else if (p == 39) {
            fg = DEFAULT_FG;
        } else if (p >= 40 && p <= 47) {
            bg = (uint8_t)(p - 40);
        } else if (p >= 100 && p <= 107) {
            bg = (uint8_t)(p - 100 + 8);
        } else if (p == 49) {
            bg = DEFAULT_BG;
        }
    }
}

static void csi(char final)
{
    int n = param(0, 1);
    switch (final) {
    case 'A': move_to(cx, cy - n); break;
    case 'B': move_to(cx, cy + n); break;
    case 'C': move_to(cx + n, cy); break;
    case 'D': move_to(cx - n, cy); break;
    case 'G': move_to(n - 1, cy); break;
    case 'd': move_to(cx, n - 1); break;
    case 'H':
    case 'f': move_to(param(1, 1) - 1, param(0, 1) - 1); break;
    case 'J': {                                 /* erase in display */
        int mode = nparams ? params[0] : 0;
        if (mode == 0) {
            clear_cells(cy, cx, cols);
            for (int r = cy + 1; r < rows; r++)
                clear_cells(r, 0, cols);
        } else if (mode == 1) {
            clear_cells(cy, 0, cx + 1);
            for (int r = 0; r < cy; r++)
                clear_cells(r, 0, cols);
        } else {
            for (int r = 0; r < rows; r++)
                clear_cells(r, 0, cols);
        }
        break;
    }
    case 'K': {                                 /* erase in line */
        int mode = nparams ? params[0] : 0;
        clear_cells(cy, mode == 0 ? cx : 0, mode == 1 ? cx + 1 : cols);
        break;
    }
    case 'm': select_graphic_rendition(); break;
    case 's': saved_x = cx, saved_y = cy; break;
    case 'u': move_to(saved_x, saved_y); break;
    case 'h':
    case 'l':
        if (private_mark && param(0, 0) == 25)
            cursor_visible = final == 'h';      /* ESC [ ? 25 h / l */
        else if (private_mark && param(0, 0) == 2027)
            ext_keys = final == 'h';            /* ESC [ ? 2027 h / l: keys with modifiers */
        else if (private_mark && param(0, 0) == 2028)
            unsaved = final == 'h';             /* ESC [ ? 2028 h / l: ask before closing */
        else if (private_mark && param(0, 0) == 2004)
            bracketed = final == 'h';           /* ESC [ ? 2004 h / l: pastes marked */
        break;
    default:
        break;                                  /* not understood: ignored */
    }
}

/* What the shell writes is UTF-8: a character of 2-4 bytes is collected
   here before it goes on the screen. */
static uint32_t u8_cp;                  /* the character so far */
static int u8_left;                     /* continuation bytes still to come */

static void feed(uint8_t c)
{
    if (state == NORMAL && u8_left > 0) {
        if ((c & 0xC0) == 0x80) {
            u8_cp = u8_cp << 6 | (c & 0x3F);
            if (--u8_left == 0)
                put_char(u8_cp >= 0xA0 ? u8_cp : 0xFFFD);  /* C1 controls: not drawn as such */
            return;
        }
        u8_left = 0;                    /* cut short: mark it, then take c anew */
        put_char(0xFFFD);
    }
    switch (state) {
    case NORMAL:
        if (c >= 0xC2 && c <= 0xF4) {   /* the lead byte of a longer character */
            u8_left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            u8_cp = c & (0x3F >> u8_left);
        } else if (c >= 0x80) {
            put_char(0xFFFD);           /* a stray byte, not UTF-8 */
        } else if (c == 0x1B) {
            state = ESCAPE;
        } else if (c == '\r') {
            cx = 0;
            wrap_pending = 0;
        } else if (c == '\n') {
            line_feed();
            wrap_pending = 0;
        } else if (c == '\b') {
            move_to(cx - 1, cy);
        } else if (c == '\t') {
            move_to((cx / 8 + 1) * 8, cy);
        } else if (c >= 32 && c < 127) {
            put_char(c);
        }                                       /* other control bytes: ignored */
        return;
    case ESCAPE:
        if (c == '[') {
            state = CSI;
            nparams = private_mark = 0;
            params[0] = 0;
            return;
        }
        if (c == 'c') {                         /* full reset */
            fg = DEFAULT_FG, bg = DEFAULT_BG, bold = inverse = 0;
            for (int r = 0; r < rows; r++)
                clear_cells(r, 0, cols);
            move_to(0, 0);
            cursor_visible = 1;
            ext_keys = bracketed = unsaved = 0;
        } else if (c == '7') {
            saved_x = cx, saved_y = cy;
        } else if (c == '8') {
            move_to(saved_x, saved_y);
        }
        state = NORMAL;
        return;
    case CSI:
        if (c == '?') {
            private_mark = 1;
        } else if (c >= '0' && c <= '9') {
            if (nparams == 0)
                nparams = 1;
            int *p = &params[nparams - 1];
            if (*p < 10000)
                *p = *p * 10 + (c - '0');
        } else if (c == ';') {
            if (nparams == 0)
                nparams = 1;            /* an empty first parameter */
            if (nparams < 8)
                params[nparams++] = 0;
        } else if (c >= 0x40 && c <= 0x7E) {
            csi((char)c);
            state = NORMAL;
        } else if (c < 0x20 || c > 0x7E) {
            state = NORMAL;             /* broken sequence: give up on it */
        }
        return;
    }
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */
/* ------------------------------------------------------------------------ */

static void draw_row(int r)
{
    const struct cell *line = lines[(head - view + r + TOTAL) % TOTAL];
    int y = PAD + r * CELL_H;
    struct place lo, hi;
    sel_range(&lo, &hi);
    int64_t n = base - view + r;
    int s0 = n < lo.line || n > hi.line ? 0 : n == lo.line ? lo.col : 0;
    int s1 = n < lo.line || n > hi.line ? 0 : n == hi.line ? hi.col : cols;
    for (int c = 0; c < cols; c++) {
        int x = PAD + c * CELL_W;
        if (c >= s0 && c < s1) {        /* selected: the default colours, swapped */
            char s[UTF8_MAX + 1];
            s[utf8_encode(line[c].ch, s)] = '\0';
            gfx_fill(&win, x, y, CELL_W, CELL_H, palette[DEFAULT_FG]);
            if (line[c].ch != ' ')
                gfx_text(&win, x, y, s, palette[DEFAULT_BG], cell_scale());
            continue;
        }
        gfx_fill(&win, x, y, CELL_W, CELL_H, palette[line[c].bg % NCOLORS]);
        if (line[c].ch != ' ') {
            char s[UTF8_MAX + 1];
            s[utf8_encode(line[c].ch, s)] = '\0';
            gfx_text(&win, x, y, s, palette[line[c].fg % NCOLORS], cell_scale());
        }
    }
    if (r == cy && view == 0 && cursor_visible && !ended) {
        int x = PAD + (wrap_pending ? cols - 1 : cx) * CELL_W;
        gfx_fill(&win, x, y + CELL_H - 3, CELL_W, 2, palette[CURSOR]);
    }
}

static void render(void)
{
    if (drawn_cy != cy || drawn_cx != cx) {
        if (drawn_cy >= 0)
            dirty[drawn_cy] = 1;    /* the old cursor goes away */
        dirty[cy] = 1;
        drawn_cx = cx;
        drawn_cy = cy;
    }
    for (int r = 0; r < rows; r++)
        if (dirty[r]) {
            draw_row(r);
            dirty[r] = 0;
        }
    if (view || note[0]) {
        char s[sizeof note + 2];
        if (note[0])
            rat_snprintf(s, sizeof(s), " %s ", note);
        else
            rat_snprintf(s, sizeof(s), ngettext(" %d line back ", " %d lines back ", (unsigned long)view), view);
        int sw = gfx_text_width(&win, s, cell_scale());
        if (sw < 16 * CELL_W) sw = 16 * CELL_W;
        gfx_fill(&win, WIDTH - PAD - sw, PAD, sw, CELL_H, palette[11]);
        gfx_text(&win, WIDTH - PAD - sw, PAD, s, palette[0], cell_scale());
    }
    gfx_show(&win);
}

static void say(const char *s)
{
    for (; *s; s++)
        feed((uint8_t)*s);
}

/* ------------------------------------------------------------------------ */
/* The program on the other end                                            */
/* ------------------------------------------------------------------------ */

/* Load the program (we act as our user: the file server checks that we
   may read it; it must also have an x bit) and start it on the slave
   end: suspended, the slave granted, then resumed. */
static int64_t start(const char *path)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    int64_t err = !(st.mode & 0111) ? RAT_EACCES : st.size == 0 ? RAT_EINVAL : 0;
    uint64_t size = (st.size + 4095) & ~4095ull;
    int64_t image = err ? err : sys_mmap(0, size);
    if (image < 0)
        err = image;
    uint64_t done = 0;
    while (!err && done < st.size) {
        int64_t n = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (n <= 0)
            err = n < 0 ? n : RAT_EIO;
        done += n > 0 ? (uint64_t)n : 0;
    }
    fs_close((uint32_t)h);

    if (!err) {
        /* argv[0], then the environment: our slave handle is fd 0, and
           1 and 2 are the same description, plus the login environment we
           inherited (HOME, USER, PATH, LOCALAPPDATA, ...) forwarded to the
           shell so every command it runs sees it too. */
        char block[2048];
        const char *base = path;
        for (const char *p = path; *p; p++)
            if (*p == '/')
                base = p + 1;
        int len = rat_snprintf(block, sizeof(block), "%s", base) + 1;   /* argv[0] */
        int argc = 1;
        for (int i = 0; i < prog_nargs; i++) {                          /* its args */
            int n = (int)strlen(prog_args[i]) + 1;
            if (len + n > (int)sizeof(block) - 256)
                break;                  /* keep room for the environment */
            memcpy(block + len, prog_args[i], (size_t)n);
            len += n;
            argc++;
        }
        int envc = 0;
        len += rat_snprintf(block + len, sizeof(block) - len,
                            "RAT_FDS=0p%u,2,0;1=0;2=0", slave) + 1;
        envc++;
        len += rat_snprintf(block + len, sizeof(block) - len, "TERM=ansi") + 1;
        envc++;
        char **envp = rat_environ();
        for (int i = 0; envp && envp[i]; i++) {
            const char *v = envp[i];
            if ((!memcmp(v, "RAT_", 4) && memcmp(v, "RAT_CWD=", 8)) || !memcmp(v, "TERM=", 5))
                continue;               /* startup vars (but the folder we are in), and our own TERM */
            int n = (int)strlen(v) + 1;
            if (len + n > (int)sizeof(block))
                break;
            memcpy(block + len, v, (size_t)n);
            len += n;
            envc++;
        }
        if (!rat_getenv("PATH")) {      /* started without a login PATH */
            len += rat_snprintf(block + len, sizeof(block) - len, "PATH=/bin:/usr/local/bin") + 1;
            envc++;
        }
        char name[16];
        rat_snprintf(name, sizeof(name), "%s", base);
        err = sys_spawn_env((void *)image, st.size, name, block, (size_t)len, (uint64_t)argc,
                            (uint64_t)envc, RAT_SPAWN_SUSPENDED);
    }
    if (image > 0)
        sys_munmap((uint64_t)image, size);
    if (err < 0)
        return err;
    int64_t pid = err;
    int64_t r = pty_grant(slave, (uint64_t)pid);
    /* It leads a session of its own, whose terminal this is: Ctrl+C and
       the like signal its foreground group, a resize sends SIGWINCH, and
       closing the window hangs up (rat/pty.h, job control). */
    if (sys_procctl(RAT_PROC_SETSID, (uint64_t)pid, 0) >= 0)
        pty_ctl(PTY_SESSION, master, (uint64_t)pid, 0);
    sys_resume((uint64_t)pid);      /* without the grant it reads end of file */
    pty_close(slave);               /* the child holds the only slave end now */
    return r < 0 ? r : pid;
}

/* Everything the program wrote so far. */
static void drain(void)
{
    static uint8_t buf[PTY_DATA_MAX];
    for (;;) {
        int64_t n = pty_read(master, buf, sizeof(buf));
        if (n > 0) {
            for (int64_t i = 0; i < n; i++)
                feed(buf[i]);
            continue;
        }
        if (n == 0 && !ended) {     /* every slave end is closed: it ended */
            ended = 1;
            char s[160], what[120];
            int64_t code = child > 0 ? sys_wait((uint64_t)child) : -1;
            end_code = code;
            rat_snprintf(what, sizeof(what), _("%s ended with code %ld"), program, code);
            rat_snprintf(s, sizeof(s), "\r\n\x1b[0;7m[%s]\x1b[0m", what);
            say(s);
            rat_printf("%s ended with code %ld\n", program, code);
        }
        break;
    }
    if (view) {
        view = 0;                   /* new output: back to the screen */
        redraw_all();
    }
    render();
}

/* ------------------------------------------------------------------------ */
/* Copy and paste                                                           */
/* ------------------------------------------------------------------------ */

static const struct cell *line_at(int64_t n)
{
    return lines[((head + (n - base)) % TOTAL + TOTAL) % TOTAL];
}

static int wrapped_at(int64_t n)
{
    int w = wrapped[((head + (n - base)) % TOTAL + TOTAL) % TOTAL];
    return w > cols ? cols : w;
}

/* The place under the mouse: between the cells it is nearest to. */
static struct place place_at(int x, int y)
{
    int r = clamp(y < PAD ? 0 : (y - PAD) / CELL_H, 0, rows - 1);
    return (struct place){ base - view + r, clamp((x - PAD + CELL_W / 2) / CELL_W, 0, cols) };
}

static int word_char(uint16_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80 ||
           c == '_' || c == '-' || c == '.' || c == '/' || c == '~' || c == '+' || c == ':' || c == '@';
}

/* Select what is at x, y: the word, or (whole) the line. */
static void select_unit(int x, int y, int whole)
{
    struct place p = place_at(x, y);
    const struct cell *l = line_at(p.line);
    int c = clamp((x - PAD) / CELL_W, 0, cols - 1), lo = c, hi = c + 1;
    if (whole)
        lo = 0, hi = cols;
    else if (word_char(l[c].ch)) {
        while (lo > 0 && word_char(l[lo - 1].ch)) lo--;
        while (hi < cols && word_char(l[hi].ch)) hi++;
    }
    sel_from = (struct place){ p.line, lo };
    sel_to = (struct place){ p.line, hi };
}

static void mouse(const struct gfx_event *ev)
{
    static uint64_t pressed_at;
    static int presses, px, py, held;
    if (ev->kind == WIN_MOUSE_PRESS && (ev->buttons & INPUT_BUTTON_LEFT) && !held) {
        uint64_t now = gfx_event_ms();
        int near = ev->x - px < CELL_W && px - ev->x < CELL_W && ev->y - py < CELL_H && py - ev->y < CELL_H;
        presses = near && now - pressed_at < 400 ? presses % 3 + 1 : 1;
        pressed_at = now;
        px = ev->x, py = ev->y;
        held = 1;
        note[0] = '\0';
        if (presses == 1) {
            unselect();
            sel_from = sel_to = place_at(ev->x, ev->y);
            selecting = 1;
        } else {
            select_unit(ev->x, ev->y, presses == 3);
            selecting = 0;
        }
    } else if (ev->kind == WIN_MOUSE_MOVE && selecting) {
        if (ev->y < PAD && view < history)              /* past an edge: scroll */
            view++;
        else if (ev->y >= PAD + rows * CELL_H && view > 0)
            view--;
        struct place p = place_at(ev->x, ev->y);
        if (same_place(p, sel_to))
            return;
        sel_to = p;
    } else if (ev->kind == WIN_MOUSE_RELEASE && !(ev->buttons & INPUT_BUTTON_LEFT) && held) {
        held = selecting = 0;
        return;
    } else {
        return;
    }
    redraw_all();
    render();
}

static void say_note(const char *s)
{
    rat_snprintf(note, sizeof note, "%s", s);
    redraw_all();
    render();
}

/* The selection onto the clipboard: lines without the blanks at their
   ends, one that wrapped joined to its next. */
static void copy(void)
{
    static char text[CLIP_TEXT_MAX + 1];
    struct place lo, hi;
    sel_range(&lo, &hi);
    if (same_place(lo, hi))
        return;
    if (lo.line < base - history)           /* its start has scrolled away */
        lo = (struct place){ base - history, 0 };
    size_t n = 0;
    int full = 0;
    for (int64_t l = lo.line; l <= hi.line && !full; l++) {
        const struct cell *line = line_at(l);
        int from = l == lo.line ? lo.col : 0, to = l == hi.line ? hi.col : cols;
        int wrap = l < hi.line ? wrapped_at(l) : 0;
        if (wrap)
            to = wrap;
        else
            while (to > from && line[to - 1].ch == ' ')
                to--;
        for (int c = from; c < to && !full; c++) {
            char u[UTF8_MAX + 1];
            size_t k = (size_t)utf8_encode(line[c].ch, u);
            if (n + k > CLIP_TEXT_MAX) {
                full = 1;
            } else {
                memcpy(text + n, u, k);
                n += k;
            }
        }
        if (l < hi.line && !wrap && !full) {
            if (n == CLIP_TEXT_MAX)
                full = 1;
            else
                text[n++] = '\n';
        }
    }
    if (full) {
        char s[sizeof note];
        rat_snprintf(s, sizeof s, _("Not copied: more than %d bytes"), CLIP_TEXT_MAX);
        say_note(s);
    } else if (n && clip_set_text(text, n) < 0) {
        say_note(_("Not copied: no clipboard"));
    }
}

/* What is still to be typed of a paste. It goes a piece at a time (see
   main): a program that reads line by line can have only so many lines
   waiting, and what does not fit is lost. */
static char pasting[CLIP_TEXT_MAX + 16];
static size_t paste_len, paste_done;
static int64_t paste_at;                /* when the last piece went */
#define PASTE_PIECE 256
#define PASTE_MS    20

static void paste_more(void)
{
    size_t n = paste_len - paste_done;
    if (n > PASTE_PIECE)
        n = PASTE_PIECE;
    if (n && !ended)
        pty_write(master, pasting + paste_done, n);
    paste_done += n;
    paste_at = sys_clock();
    if (paste_done >= paste_len || ended)
        paste_len = paste_done = 0;
}

static void paste(void)
{
    static char text[CLIP_TEXT_MAX + 1];
    if (ended || paste_len || clip_get_text(text, sizeof text) <= 0)
        return;
    size_t n = 0;
    if (bracketed)
        for (const char *m = "\x1b[200~"; *m; m++)
            pasting[n++] = *m;
    for (const char *p = text; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n' || c == '\r') {
            if (c == '\r' && p[1] == '\n')
                p++;
            pasting[n++] = '\r';
        } else if (c == 0xC2 && (unsigned char)p[1] >= 0x80 && (unsigned char)p[1] < 0xA0) {
            p++;                        /* a control character of Latin-1's */
        } else if (c == '\t' || (c >= 0x20 && c != 0x7F)) {
            pasting[n++] = (char)c;
        }
    }
    if (bracketed)
        for (const char *m = "\x1b[201~"; *m; m++)
            pasting[n++] = *m;
    paste_len = n;
    paste_done = 0;
    paste_more();
    if (view) {
        view = 0;
        redraw_all();
        render();
    }
}

/* ------------------------------------------------------------------------ */
/* Keys                                                                     */
/* ------------------------------------------------------------------------ */

/* With ESC [ ? 2027 h, the keys a full-screen program wants as xterm
   sends them: a modifier number m = 1 + Shift + 2 Alt + 4 Ctrl after the
   key's, when one is held (ESC [ 1 ; 2 A is Shift+Up; ESC [ 3 ; 5 ~
   Ctrl+Delete), the F-keys (ESC O P ... ESC [ 2 4 ~), Insert and
   Shift+Tab (ESC [ Z). 1 and the sequence in buf, or 0: as usual. */
static int extended_key(const struct input_key *k, char *buf, size_t size)
{
    int m = 1 + ((k->modifiers & INPUT_MOD_SHIFT) ? 1 : 0) + ((k->modifiers & INPUT_MOD_ALT) ? 2 : 0) +
            ((k->modifiers & INPUT_MOD_CTRL) ? 4 : 0);
    char letter = 0;
    int tilde = 0;
    if (k->extended) {
        switch (k->scancode) {
        case 0x48: letter = 'A'; break;
        case 0x50: letter = 'B'; break;
        case 0x4D: letter = 'C'; break;
        case 0x4B: letter = 'D'; break;
        case 0x47: letter = 'H'; break;
        case 0x4F: letter = 'F'; break;
        case 0x52: tilde = 2; break;            /* Insert */
        case 0x53: tilde = 3; break;
        case 0x49: tilde = 5; break;
        case 0x51: tilde = 6; break;
        default: return 0;
        }
        if (m == 1 && letter)
            return 0;                           /* a plain arrow, Home, End: as ever */
    } else if (k->scancode >= 0x3B && k->scancode <= 0x3E) {
        letter = (char)('P' + k->scancode - 0x3B);  /* F1-F4 */
        if (m == 1) {
            rat_snprintf(buf, size, "\x1bO%c", letter);
            return 1;
        }
    } else if (k->scancode >= 0x3F && k->scancode <= 0x44) {
        static const int f5_10[] = { 15, 17, 18, 19, 20, 21 };
        tilde = f5_10[k->scancode - 0x3F];
    } else if (k->scancode == 0x57 || k->scancode == 0x58) {
        tilde = k->scancode == 0x57 ? 23 : 24;  /* F11, F12 */
    } else if (k->scancode == 0x0F && (k->modifiers & INPUT_MOD_SHIFT)) {
        rat_snprintf(buf, size, "\x1b[Z");
        return 1;
    } else {
        return 0;
    }
    if (letter)
        rat_snprintf(buf, size, "\x1b[1;%d%c", m, letter);
    else if (m == 1)
        rat_snprintf(buf, size, "\x1b[%d~", tilde);
    else
        rat_snprintf(buf, size, "\x1b[%d;%d~", tilde, m);
    return 1;
}

static void key(const struct input_key *k)
{
    int shift = (k->modifiers & INPUT_MOD_SHIFT) != 0;
    int ctrl = (k->modifiers & INPUT_MOD_CTRL) != 0;
    if (!k->pressed)
        return;
    if (note[0]) {
        note[0] = '\0';
        redraw_all();
        render();
    }

    if (ctrl && shift && !k->extended && (k->ascii == 'c' || k->ascii == 'C' || k->ascii == 3)) {
        copy();
        return;
    }
    if (ctrl && shift && !k->extended && (k->ascii == 'v' || k->ascii == 'V' || k->ascii == 22)) {
        paste();
        return;
    }

    if (shift && k->extended && (k->scancode == 0x49 || k->scancode == 0x51)) {
        int step = rows / 2;
        view = clamp(view + (k->scancode == 0x49 ? step : -step), 0, history);
        redraw_all();
        render();
        return;
    }

    if (ctrl && shift && !k->extended && k->scancode == 0x21) {  /* Ctrl-Shift-F: font */
        char path[FS_PATH_MAX];
        int prc = gfx_pick_font(path, sizeof path);
        if (prc == 0 && !(font_picked = term_set_font(path))) {
            use_look_font(&look_font);
            gfx_warning(_("That font does not fit the terminal's cell."));
        }
        gfx_request_focus(&win);
        redraw_all();
        render();
        return;
    }
    if (ended)
        return;

    const char *seq = NULL;
    char one[UTF8_MAX + 1] = { 0 };
    char ext[16];
    if (ext_keys && extended_key(k, ext, sizeof ext)) {
        seq = ext;
    } else if (k->extended) {
        switch (k->scancode) {
        case 0x48: seq = "\x1b[A"; break;
        case 0x50: seq = "\x1b[B"; break;
        case 0x4D: seq = "\x1b[C"; break;
        case 0x4B: seq = "\x1b[D"; break;
        case 0x47: seq = "\x1b[H"; break;
        case 0x4F: seq = "\x1b[F"; break;
        case 0x53: seq = "\x1b[3~"; break;
        case 0x49: seq = "\x1b[5~"; break;
        case 0x51: seq = "\x1b[6~"; break;
        case 0x1C: seq = "\r"; break;
        }
    } else if (k->scancode == 0x1C) {
        seq = "\r";
    } else if (k->scancode == 0x0E) {
        seq = "\x7f";
    } else if (k->scancode == 0x01) {
        seq = "\x1b";
    }
    if (!seq && k->ch >= 0x80) {
        one[utf8_encode(k->ch, one)] = 0;   /* ő and the like go as UTF-8 */
        seq = one;
    } else if (!seq && k->ascii) {
        char c = k->ascii;
        if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '[' || c == '\\'))
            c = (char)(c & 0x1F);   /* Ctrl-C = 3, Ctrl-D = 4, ... */
        one[0] = c;
        seq = one;
    }
    if (!seq)
        return;
    pty_write(master, seq, strlen(seq));
    if (view) {
        view = 0;                   /* typing goes back to the screen */
        redraw_all();
        render();
    }
}

/* Tell the pty (and through it the program, TIOCGWINSZ) the grid's size. */
static void tell_size(void)
{
    struct pty_attr a;
    if (ended || pty_getattr(master, &a) < 0)
        return;
    a.rows = (uint16_t)rows;
    a.cols = (uint16_t)cols;
    pty_setattr(master, &a);
}

/* The window is width x height now (maximised or restored): as many cells as
   fit. The cursor's line stays on screen: a shorter grid scrolls lines into
   the history, a taller one brings history lines back. */
static void resize(int width, int height)
{
    int ncols = clamp((width - 2 * PAD) / CELL_W, 20, MAX_COLS);
    int nrows = clamp((height - 2 * PAD) / CELL_H, 5, MAX_ROWS);

    unselect();
    if (ncols > cols)               /* cells never shown at this width: blank */
        for (int l = 0; l < TOTAL; l++)
            for (int c = cols; c < ncols; c++)
                lines[l][c] = (struct cell){ ' ', DEFAULT_FG, DEFAULT_BG };
    cols = ncols;

    if (nrows < rows) {
        int shift = cy - nrows + 1;
        if (shift > 0) {
            head = (head + shift) % TOTAL;
            base += shift;
            history += shift;
            cy -= shift;
            saved_y = clamp(saved_y - shift, 0, nrows - 1);
        }
    } else if (nrows > rows) {
        int pull = nrows - rows < history ? nrows - rows : history;
        head = (head - pull + TOTAL) % TOTAL;
        base -= pull;
        history -= pull;
        cy += pull;
        saved_y += pull;
        for (int r = rows + pull; r < nrows; r++) {     /* below the old screen */
            struct cell *line = lines[(head + r) % TOTAL];
            wrapped[(head + r) % TOTAL] = 0;
            for (int c = 0; c < MAX_COLS; c++)
                line[c] = (struct cell){ ' ', DEFAULT_FG, DEFAULT_BG };
        }
    }
    rows = nrows;
    if (history > TOTAL - rows)
        history = TOTAL - rows;
    cx = clamp(cx, 0, cols - 1);
    saved_x = clamp(saved_x, 0, cols - 1);
    saved_y = clamp(saved_y, 0, rows - 1);
    wrap_pending = 0;
    view = 0;
    drawn_cx = drawn_cy = -1;

    gfx_fill(&win, 0, 0, win.width, win.height, palette[DEFAULT_BG]);   /* the margins */
    redraw_all();
    render();
    tell_size();
}

int main(uint64_t arg0, uint64_t arg1)
{
    int argc = (int)arg0;
    char **argv = (char **)arg1;
    textdomain("terminal");
    const char *title = _("Terminal");
    int i = 1;
    if (i + 1 < argc && !strcmp(argv[i], "-T")) {
        title = argv[i + 1];
        i += 2;
    }
    if (i < argc) {
        program = argv[i];
        prog_args = argv + i + 1;
        prog_nargs = argc - i - 1;
        own_program = 1;
    }

    /* A program's own window opens apart from the login terminal's spot. */
    int wx = own_program ? 140 : 360, wy = own_program ? 90 : 330;
    if (gfx_open_resizable_at(&win, wx, wy, WIDTH, HEIGHT, title) < 0)
        return 2;
    load_look(NULL);                    /* the theme's colours; the default font, if any */
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, palette[DEFAULT_BG]);
    for (int r = 0; r < rows; r++)
        clear_cells(r, 0, cols);

    if (pty_create(&master, &slave) < 0) {
        say(_("No pseudo-terminal service."));
        ended = 1;
    } else {
        pty_pid = sys_lookup("pty");
        pty_notify(master);
        tell_size();
        child = start(program);
        if (child < 0) {
            char s[160];
            rat_snprintf(s, sizeof(s), _("Cannot start %.40s (%ld)."), program, child);
            say(s);
            pty_close(slave);
            ended = 1;
        }
    }
    render();

    for (;;) {
        struct gfx_event ev;
        if (paste_len) {
            gfx_wait_timeout(&win, &ev, PASTE_MS);
            if (sys_clock() - paste_at >= PASTE_MS * 1000000ll)
                paste_more();       /* also when its echo keeps us busy */
            if (ev.type == GFX_EVENT_TIMEOUT)
                continue;
        } else {
            gfx_wait(&win, &ev);
        }
        if (ev.type == WIN_EVENT_CLOSE) {
            if (unsaved && !ended && !gfx_confirm(_("The program in this window has changes that are not saved. Close it anyway?")))
                continue;
            pty_close(master);      /* the program reads end of file */
            gfx_close(&win);
            return 0;
        }
        if (ev.type == WIN_EVENT_LOOK) {        /* the session's theme changed */
            load_look(ev.theme);
            gfx_fill(&win, 0, 0, win.width, win.height, palette[DEFAULT_BG]);   /* the margins */
            redraw_all();
            render();
        } else if (ev.type == WIN_EVENT_RESIZE) {
            resize(ev.width, ev.height);
        } else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_WHEEL) {
            /* the wheel looks back through the history, 3 lines a notch */
            int was = view;
            view = clamp(view - ev.wheel * 3, 0, history);
            if (view != was) {
                redraw_all();
                render();
            }
        } else if (ev.type == WIN_EVENT_MOUSE)
            mouse(&ev);
        else if (ev.type == WIN_EVENT_KEY)
            key(&ev.key);
        else if (ev.type == GFX_EVENT_MESSAGE && ev.from == pty_pid &&
                 ev.message.type == PTY_MSG_OUTPUT)
            drain();
        if (own_program && ended && end_code == 0) {   /* the app is done */
            pty_close(master);
            gfx_close(&win);
            return 0;
        }
    }
}
