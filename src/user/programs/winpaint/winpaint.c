/*
 * winpaint - a little paint program.
 *
 * The picture lives in its own buffer (img, up to 512x512); the canvas area of
 * the window is a viewport that shows it at an integer zoom, scrolled with the
 * scrollbars on the right and bottom. A left tool panel picks the tool (brush,
 * eraser, fill, rectangle, ellipse, pen), the brush size and the zoom; the top
 * menu bar has File (open/save), Edit (clear, ink) and Image (canvas size).
 *
 * Files: BMP, TGA and ICO, chosen by the name's extension. Opening a file sets
 * the canvas to the file's size.
 *   Ctrl-S save   Ctrl-O open   Ctrl-K ink   Ctrl-+/- zoom
 *   Ctrl-C copy the picture   Ctrl-V paste one, at the corner in view
 *
 * Started with a command line: "winpaint [n]"; n picks the colour scheme.
 * The window's furniture (menu bar, tools, scrollbars, menus) is drawn in
 * the user's theme, through uitheme like the system dialogs.
 */

#include "rat.h"
#include "gfx.h"
#include "clip.h"
#include "fs.h"
#include "uitheme.h"
#include "libintl.h"

#define _(s)  gettext(s)
#define N_(s) (s)                 /* marked; translated where shown */

/* ---- window geometry --------------------------------------------------- */
#define WIDTH     500
#define HEIGHT    360
#define MENU_H    30                /* menu bar across the top */
#define TOOLBAR_W 40                /* tool panel down the left */
#define SB        12                /* scrollbar thickness */
#define TEXT_Y    (HEIGHT - 26)     /* status line across the bottom */
#define VX        TOOLBAR_W         /* viewport: shows the image */
#define VY        MENU_H
#define VW        (WIDTH - VX - SB)
#define VH        (TEXT_Y - VY - SB)
#define BACKDROP  (T.outlined ? T.dim : T.rule) /* around an image smaller than the view */

static struct ui_theme T;          /* the user's theme (ui_theme_load) */
/* A line `t.line` thick in an outlined theme (Retro), else a 1-pixel rule. */
#define RULE_W    (T.outlined ? T.line : 1)
#define RULE_C    (T.outlined ? T.ink : T.rule)

/* ---- the image --------------------------------------------------------- */
#define IMG_MAX   512
static uint32_t img[IMG_MAX * IMG_MAX];     /* 1 MiB: the picture */
static int img_w = 320, img_h = 220;
static int zoom = 1;                        /* 1,2,4,8,16 */
static int view_x, view_y;                  /* top-left image pixel shown */

static const uint32_t inks[]   = { 0x2980B9, 0xC0392B };
static const uint32_t papers[] = { 0xFFFFFF, 0xFFF8E7 };

static struct gfx_window win;
static uint32_t ink, paper;
static char status[64];

/* ---- tools ------------------------------------------------------------- */
enum tool { T_BRUSH, T_ERASER, T_BUCKET, T_RECT, T_CIRCLE, T_PATH };
static const struct tooldef { const char *label, *name; int tool; } tools[] = {
    { "B",  N_("Brush"),  T_BRUSH  },       /* the letter on the button, the name */
    { "E",  N_("Eraser"), T_ERASER },
    { "F",  N_("Fill"),   T_BUCKET },
    { "Rc", N_("Rect"),   T_RECT   },
    { "Ci", N_("Circle"), T_CIRCLE },
    { "Pn", N_("Path"),   T_PATH   },
};
#define N_TOOLS (int)(sizeof tools / sizeof tools[0])
#define TB_X    2
#define TB_W    36
#define TB_BTN  30
#define SIZE_Y  (VY + 4 + N_TOOLS * TB_BTN + 6)      /* brush-size swatches */
#define ZOOM_Y  (SIZE_Y + 2 * 18 + 6)                /* zoom buttons */
static const int sizes[] = { 1, 2, 4, 8 };

static int tool = T_BRUSH;
static int brush_px = 2;

/* ---- menus ------------------------------------------------------------- */
enum { ACT_OPEN = 1, ACT_SAVE, ACT_CLEAR, ACT_INK, ACT_COPY, ACT_PASTE, ACT_CLOSE, ACT_SEP,
       ACT_SZ16, ACT_SZ32, ACT_SZ48, ACT_SZ64, ACT_SZ128, ACT_SZ256, ACT_SZCUSTOM };
struct mitem { const char *label, *sc; int act; };
static const struct mitem m_file[] = {
    { N_("Open"),  "^O", ACT_OPEN  }, { N_("Save"),  "^S", ACT_SAVE  },
    { "",          "",   ACT_SEP   }, { N_("Close"), "",   ACT_CLOSE },
};
static const struct mitem m_edit[] = {
    { N_("Copy"),  "^C", ACT_COPY  }, { N_("Paste"), "^V", ACT_PASTE },
    { N_("Clear"), "",   ACT_CLEAR }, { N_("Ink"),   "^K", ACT_INK   },
};
static const struct mitem m_image[] = {
    { "16 x 16",   "", ACT_SZ16 },  { "32 x 32",   "", ACT_SZ32 },
    { "48 x 48",   "", ACT_SZ48 },  { "64 x 64",   "", ACT_SZ64 },
    { "128 x 128", "", ACT_SZ128 }, { "256 x 256", "", ACT_SZ256 },
    { N_("Custom..."), "", ACT_SZCUSTOM },
};
/* x and w: where the title sits on the bar, set by layout_menus() from the
   titles in the user's language. */
static struct menu_def { const char *name; const struct mitem *items; int n; int x, w; } menus[] = {
    { N_("File"),  m_file,  4, 4,   48 },
    { N_("Edit"),  m_edit,  4, 52,  48 },
    { N_("Image"), m_image, 7, 100, 48 },
};
#define N_MENUS (int)(sizeof menus / sizeof menus[0])
#define MENU_W_MAX 240
#define MENU_W  cur_menu_w      /* the open dropdown's width (menu_width) */
static int cur_menu_w = 120;
#define ITEM_H  20
#define MPAD    3
static uint32_t menu_save[MENU_W_MAX * 160];    /* canvas under an open dropdown */

static int quit;
static int changed;                         /* the picture is not as it was saved or opened */
static int cropped;                         /* the file opened last was larger than a canvas */
static int painting;                        /* the button went down on the canvas */

/* ---- preview trail (rubber-band shapes, pen), in image coordinates ----- */
struct savedpx { int x, y; uint32_t c; };
#define OUTLINE_MAX 8192
static struct savedpx outline_save[OUTLINE_MAX];
static int outline_n, preview;

static int shaping, sh_x0, sh_y0;           /* rect/ellipse being dragged */
static int pen_active, pen_lx, pen_ly;      /* pen between clicks */
static uint64_t last_click_ms;
static int last_ix, last_iy;                /* previous brush point (image) */

/* ---- flood fill -------------------------------------------------------- */
#define FLOOD_MAX 8192
static int flood_x[FLOOD_MAX], flood_y[FLOOD_MAX];

/* ---- scratch ----------------------------------------------------------- */
#define LOAD_MAX_W 2048
static uint8_t io_buf[4096];

/* ------------------------------------------------------------------------ */
/* Little-endian numbers (BMP/TGA/ICO byte order, and x86's).                */
/* ------------------------------------------------------------------------ */
static void put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_u32(uint8_t *p, uint32_t v)
{ p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint16_t get_u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get_u32(const uint8_t *p)
{ return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int isqrtl(long n) { long r = 0; while ((r + 1) * (r + 1) <= n) r++; return (int)r; }

/* ------------------------------------------------------------------------ */
/* The viewport: rendering the image into the window                         */
/* ------------------------------------------------------------------------ */
static int view_max_x(void) { int m = img_w - VW / zoom; return m > 0 ? m : 0; }
static int view_max_y(void) { int m = img_h - VH / zoom; return m > 0 ? m : 0; }
static void clamp_view(void)
{
    if (view_x < 0) view_x = 0;
    if (view_x > view_max_x()) view_x = view_max_x();
    if (view_y < 0) view_y = 0;
    if (view_y > view_max_y()) view_y = view_max_y();
}

/* Paint one window rectangle of the viewport from the image (or the backdrop,
   outside the image). All rendering goes through here. */
static void blit(int wx0, int wy0, int wx1, int wy1)
{
    if (wx0 < VX) wx0 = VX;
    if (wy0 < VY) wy0 = VY;
    if (wx1 > VX + VW) wx1 = VX + VW;
    if (wy1 > VY + VH) wy1 = VY + VH;
    for (int wy = wy0; wy < wy1; wy++) {
        int iy = view_y + (wy - VY) / zoom;
        uint32_t *dst = &win.pixels[(uint64_t)wy * win.width];
        for (int wx = wx0; wx < wx1; wx++) {
            int ix = view_x + (wx - VX) / zoom;
            dst[wx] = (ix < img_w && iy < img_h) ? img[iy * img_w + ix] : BACKDROP;
        }
    }
    if (wx1 > wx0 && wy1 > wy0)
        gfx_damage(&win, wx0, wy0, wx1 - wx0, wy1 - wy0);
}

static void render_view(void) { blit(VX, VY, VX + VW, VY + VH); }

/* Render just the window area showing this image rectangle. */
static void render_img_rect(int ix0, int iy0, int ix1, int iy1)
{
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 >= img_w) ix1 = img_w - 1;
    if (iy1 >= img_h) iy1 = img_h - 1;
    if (ix0 > ix1 || iy0 > iy1) return;
    blit(VX + (ix0 - view_x) * zoom, VY + (iy0 - view_y) * zoom,
         VX + (ix1 + 1 - view_x) * zoom, VY + (iy1 + 1 - view_y) * zoom);
}

/* A dirty rectangle in image space, flushed to the viewport after an edit. */
static int dx0, dy0, dx1, dy1, dirty;
static void dmark(int x, int y)
{
    if (!dirty) { dx0 = dx1 = x; dy0 = dy1 = y; dirty = 1; return; }
    if (x < dx0) dx0 = x;
    if (x > dx1) dx1 = x;
    if (y < dy0) dy0 = y;
    if (y > dy1) dy1 = y;
}
static void flush_img(void) { if (dirty) { render_img_rect(dx0, dy0, dx1, dy1); dirty = 0; } }

/* ------------------------------------------------------------------------ */
/* Image-space drawing primitives                                            */
/* ------------------------------------------------------------------------ */
static void iplot(int x, int y, uint32_t c)
{
    if (x < 0 || x >= img_w || y < 0 || y >= img_h)
        return;
    int i = y * img_w + x;
    if (preview && outline_n < OUTLINE_MAX) {
        outline_save[outline_n].x = x; outline_save[outline_n].y = y;
        outline_save[outline_n].c = img[i]; outline_n++;
    }
    if (!preview) changed = 1;
    img[i] = c;
    dmark(x, y);
}

/* Undo the last preview, newest-first so a twice-covered pixel ends on its
   original colour, not the ink it was given. */
static void preview_clear(void)
{
    for (int i = outline_n - 1; i >= 0; i--) {
        int x = outline_save[i].x, y = outline_save[i].y;
        img[y * img_w + x] = outline_save[i].c;
        dmark(x, y);
    }
    outline_n = 0;
}

static void istamp(int cx, int cy, int r, uint32_t c)
{
    if (r <= 0) { iplot(cx, cy, c); return; }
    for (int dy = -r; dy <= r; dy++) {
        int w = isqrtl((long)r * r - (long)dy * dy);
        for (int dx = -w; dx <= w; dx++)
            iplot(cx + dx, cy + dy, c);
    }
}

static void brush_to(int x, int y, uint32_t c, int r)
{
    int dx = x - last_ix, dy = y - last_iy;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int steps = ax > ay ? ax : ay; if (steps < 1) steps = 1;
    for (int i = 1; i <= steps; i++)
        istamp(last_ix + dx * i / steps, last_iy + dy * i / steps, r, c);
    last_ix = x; last_iy = y;
}

static void draw_seg(int x0, int y0, int x1, int y1, uint32_t c)
{
    int dx = x1 - x0, dy = y1 - y0;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    if (ax >= ay) {
        int err = ax / 2, y = y0;
        for (int x = x0;; x += sx) { iplot(x, y, c); if (x == x1) break;
            err -= ay; if (err < 0) { y += sy; err += ax; } }
    } else {
        int err = ay / 2, x = x0;
        for (int y = y0;; y += sy) { iplot(x, y, c); if (y == y1) break;
            err -= ax; if (err < 0) { x += sx; err += ay; } }
    }
}

static void draw_rect(int x0, int y0, int x1, int y1, uint32_t c)
{
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    for (int x = x0; x <= x1; x++) { iplot(x, y0, c); iplot(x, y1, c); }
    for (int y = y0; y <= y1; y++) { iplot(x0, y, c); iplot(x1, y, c); }
}

static void draw_ellipse(int x0, int y0, int x1, int y1, uint32_t c)
{
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    int a = (x1 - x0) / 2, b = (y1 - y0) / 2, cx = x0 + a, cy = y0 + b;
    if (a < 1 || b < 1) { draw_rect(x0, y0, x1, y1, c); return; }
    long a2 = (long)a * a, b2 = (long)b * b;
    for (int dx = -a; dx <= a; dx++) {
        int dy = isqrtl(b2 * (a2 - (long)dx * dx) / a2);
        iplot(cx + dx, cy + dy, c); iplot(cx + dx, cy - dy, c);
    }
    for (int dy = -b; dy <= b; dy++) {
        int dx = isqrtl(a2 * (b2 - (long)dy * dy) / b2);
        iplot(cx + dx, cy + dy, c); iplot(cx - dx, cy + dy, c);
    }
}

static int samec(int x, int y, uint32_t c)
{ return x >= 0 && x < img_w && y >= 0 && y < img_h && img[y * img_w + x] == c; }

static void bucket(int sx, int sy, uint32_t newc)
{
    if (sx < 0 || sx >= img_w || sy < 0 || sy >= img_h) return;
    uint32_t oldc = img[sy * img_w + sx];
    if (oldc == newc) return;
    changed = 1;
    int sp = 0; flood_x[sp] = sx; flood_y[sp] = sy; sp++;
    while (sp > 0) {
        sp--; int x = flood_x[sp], y = flood_y[sp];
        if (!samec(x, y, oldc)) continue;
        int xl = x; while (samec(xl - 1, y, oldc)) xl--;
        int xr = x; while (samec(xr + 1, y, oldc)) xr++;
        for (int i = xl; i <= xr; i++) img[y * img_w + i] = newc;
        for (int ny = y - 1; ny <= y + 1; ny += 2) {
            int i = xl;
            while (i <= xr) {
                while (i <= xr && !samec(i, ny, oldc)) i++;
                if (i > xr) break;
                if (sp < FLOOD_MAX) { flood_x[sp] = i; flood_y[sp] = ny; sp++; }
                while (i <= xr && samec(i, ny, oldc)) i++;
            }
        }
    }
    dmark(0, 0); dmark(img_w - 1, img_h - 1);
}

/* ------------------------------------------------------------------------ */
/* Chrome: menu bar, tool panel, scrollbars, status line                     */
/* ------------------------------------------------------------------------ */
static const char *tool_name(void)
{ for (int i = 0; i < N_TOOLS; i++) if (tools[i].tool == tool) return _(tools[i].name); return "?"; }

static void draw_bar(int active)
{
    gfx_fill(&win, 0, 0, WIDTH, MENU_H, T.strip);
    for (int i = 0; i < N_MENUS; i++) {
        int on = i == active;
        if (on)
            gfx_fill(&win, menus[i].x, 0, menus[i].w, MENU_H - 1, T.menu_hover);
        gfx_text(&win, menus[i].x + 8, 7, _(menus[i].name), on ? T.onsel : T.text, 2);
    }
    char hint[64];
    if (tool == T_BRUSH || tool == T_ERASER)
        rat_snprintf(hint, sizeof hint, "%s %dpx %d%%", tool_name(), brush_px, zoom * 100);
    else
        rat_snprintf(hint, sizeof hint, "%s %d%%", tool_name(), zoom * 100);
    gfx_text(&win, WIDTH - 8 - gfx_text_width(&win, hint, 2), 7, hint, T.dim, 2);
    gfx_fill(&win, 0, MENU_H - RULE_W, WIDTH, RULE_W, RULE_C);
}
static void draw_header(void) { draw_bar(-1); }

static void note(const char *s) { rat_snprintf(status, sizeof(status), "%s", s); }

static void draw_status(void)
{
    gfx_fill(&win, 0, TEXT_Y, WIDTH, HEIGHT - TEXT_Y, T.strip);
    gfx_fill(&win, 0, TEXT_Y, WIDTH, RULE_W, RULE_C);
    char info[32];
    rat_snprintf(info, sizeof info, "%dx%d  %d%%", img_w, img_h, zoom * 100);
    gfx_text(&win, 8, TEXT_Y + 6, info, T.text, 2);
    if (status[0])
        gfx_text(&win, WIDTH - 8 - gfx_text_width(&win, status, 2), TEXT_Y + 6, status, 0x2E7D32, 2);
}

/* A filled disk straight into the window: the brush-size swatches. */
static void disk(int cx, int cy, int r, uint32_t c)
{
    if (r <= 0) { gfx_fill(&win, cx, cy, 1, 1, c); return; }
    for (int dy = -r; dy <= r; dy++) {
        int dx = isqrtl((long)r * r - (long)dy * dy);
        gfx_fill(&win, cx - dx, cy + dy, 2 * dx + 1, 1, c);
    }
}

/* A tool button: the selection colour when chosen; outlined in ink in an
   outlined theme. */
static void tool_box(int x, int y, int w, int h, int on)
{
    gfx_fill(&win, x, y, w, h, on ? T.sel : T.field);
    if (T.outlined)
        ui_outline(&win, x, y, w, h, 1, T.ink);
}

static void draw_toolbar(void)
{
    gfx_fill(&win, 0, VY, TOOLBAR_W, TEXT_Y - VY, T.strip);
    gfx_fill(&win, TOOLBAR_W - RULE_W, VY, RULE_W, TEXT_Y - VY, RULE_C);
    for (int i = 0; i < N_TOOLS; i++) {
        int by = VY + 4 + i * TB_BTN, h = TB_BTN - 3, on = tools[i].tool == tool;
        tool_box(TB_X, by, TB_W, h, on);
        gfx_text(&win, TB_X + (TB_W - (int)strlen(tools[i].label) * 8) / 2,
                 by + (h - 16) / 2, tools[i].label, on ? T.onsel : T.text, 2);
    }
    for (int s = 0; s < 4; s++) {
        int bx = TB_X + (s % 2) * 18, by = SIZE_Y + (s / 2) * 18, on = sizes[s] == brush_px;
        tool_box(bx, by, 16, 16, on);
        int r = sizes[s] / 2; if (r > 6) r = 6;
        disk(bx + 8, by + 8, r, on ? T.onsel : T.text);
    }
    tool_box(TB_X, ZOOM_Y, 16, 16, 0);                        /* zoom out */
    gfx_text(&win, TB_X + 6, ZOOM_Y + 4, "-", T.text, 2);
    tool_box(TB_X + 18, ZOOM_Y, 16, 16, 0);                   /* zoom in */
    gfx_text(&win, TB_X + 22, ZOOM_Y + 4, "+", T.text, 2);
    tool_box(TB_X, ZOOM_Y + 18, 34, 15, 0);                   /* fit */
    gfx_text(&win, TB_X + 6, ZOOM_Y + 20, "Fit", T.text, 2);
}

static void scroll_thumb(int x, int y, int w, int h)
{
    gfx_fill(&win, x, y, w, h, T.sb_thumb);
    if (T.outlined)
        ui_outline(&win, x, y, w, h, 1, T.ink);
}

static void draw_scrollbars(void)
{
    gfx_fill(&win, VX + VW, VY, SB, VH, T.sb_track);          /* vertical track */
    if (img_h * zoom > VH) {
        int th = VH * (VH / zoom) / img_h; if (th < 12) th = 12;
        int ty = view_max_y() ? (VH - th) * view_y / view_max_y() : 0;
        scroll_thumb(VX + VW + 2, VY + ty, SB - 4, th);
    }
    gfx_fill(&win, VX, VY + VH, VW, SB, T.sb_track);          /* horizontal track */
    if (img_w * zoom > VW) {
        int tw = VW * (VW / zoom) / img_w; if (tw < 12) tw = 12;
        int tx = view_max_x() ? (VW - tw) * view_x / view_max_x() : 0;
        scroll_thumb(VX + tx, VY + VH + 2, tw, SB - 4);
    }
    gfx_fill(&win, VX + VW, VY + VH, SB, SB, T.strip);        /* corner */
}

static void redraw_canvas(void) { render_view(); draw_scrollbars(); draw_bar(-1); draw_status(); }

static int fit_zoom(void)
{ int zx = VW / img_w, zy = VH / img_h, z = zx < zy ? zx : zy; if (z < 1) z = 1; if (z > 16) z = 16; return z; }

static void set_zoom(int z)
{ if (z < 1) z = 1; if (z > 16) z = 16; zoom = z; clamp_view(); redraw_canvas(); draw_toolbar(); }

static void resize_canvas(int nw, int nh)
{
    if (nw < 1) nw = 1;
    if (nw > IMG_MAX) nw = IMG_MAX;
    if (nh < 1) nh = 1;
    if (nh > IMG_MAX) nh = IMG_MAX;
    int ow = img_w, oh = img_h;
    changed = 1;
    if (nw <= ow) {                         /* new row start <= old: copy forward */
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++)
                img[y * nw + x] = (y < oh && x < ow) ? img[y * ow + x] : paper;
    } else {                                /* new row start > old: copy backward */
        for (int y = nh - 1; y >= 0; y--)
            for (int x = nw - 1; x >= 0; x--)
                img[y * nw + x] = (y < oh && x < ow) ? img[y * ow + x] : paper;
    }
    img_w = nw; img_h = nh; view_x = view_y = 0; zoom = fit_zoom();
    redraw_canvas(); draw_toolbar();
}

/* ------------------------------------------------------------------------ */
/* BMP                                                                       */
/* ------------------------------------------------------------------------ */
static int64_t read_exact(uint32_t h, uint64_t off, uint8_t *buf, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        int64_t r = fs_read(h, off + done, buf + done, n - done);
        if (r < 0) return r;
        if (r == 0) break;
        done += (uint32_t)r;
    }
    return done;
}

/* Saving goes to a file beside the old one, which it replaces when it is
   complete: a full disk leaves the old picture. */
static int64_t save_begin(const char *path, char tmp[FS_PATH_MAX])
{
    if (strlen(path) + 5 > FS_PATH_MAX) return RAT_ENAMETOOLONG;    /* never another file's name */
    rat_snprintf(tmp, FS_PATH_MAX, "%s.tmp", path);
    int64_t h = fs_open(tmp, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h >= 0) fs_truncate((uint32_t)h);
    return h;
}
static int64_t save_write(int64_t h, uint64_t off, const void *data, size_t n)
{
    int64_t r = fs_write((uint32_t)h, off, data, n);
    return r < 0 ? r : r != (int64_t)n ? RAT_ENOSPC : 0;
}
static int save_drop(int64_t h, const char *tmp, int64_t err)
{ fs_close((uint32_t)h); fs_delete(tmp); return (int)err; }
static int save_end(int64_t h, const char *tmp, const char *path)
{
    int64_t r = fs_close((uint32_t)h);
    if (r >= 0) r = fs_rename(tmp, path);
    if (r < 0) fs_delete(tmp);
    return r < 0 ? (int)r : 0;
}

static int save_bmp(const char *path)
{
    int rowbytes = img_w * 3, pad = (4 - rowbytes % 4) % 4, stride = rowbytes + pad;
    uint32_t pixbytes = (uint32_t)stride * img_h, filesize = 54 + pixbytes;
    char tmp[FS_PATH_MAX];
    int64_t h = save_begin(path, tmp);
    if (h < 0) return (int)h;
    uint8_t hd[54]; memset(hd, 0, sizeof(hd));
    hd[0] = 'B'; hd[1] = 'M';
    put_u32(hd + 2, filesize); put_u32(hd + 10, 54); put_u32(hd + 14, 40);
    put_u32(hd + 18, img_w); put_u32(hd + 22, img_h);
    put_u16(hd + 26, 1); put_u16(hd + 28, 24); put_u32(hd + 34, pixbytes);
    put_u32(hd + 38, 2835); put_u32(hd + 42, 2835);
    uint64_t off = 0;
    int64_t r = save_write(h, off, hd, sizeof(hd));
    if (r < 0) return save_drop(h, tmp, r);
    off += sizeof(hd);
    for (int iy = img_h - 1; iy >= 0; iy--) {
        const uint32_t *src = &img[iy * img_w]; int o = 0;
        for (int x = 0; x < img_w; x++) {
            uint32_t px = src[x];
            io_buf[o++] = (uint8_t)px; io_buf[o++] = (uint8_t)(px >> 8); io_buf[o++] = (uint8_t)(px >> 16);
        }
        for (int p = 0; p < pad; p++) io_buf[o++] = 0;
        r = save_write(h, off, io_buf, (size_t)o);
        if (r < 0) return save_drop(h, tmp, r);
        off += (uint64_t)o;
    }
    return save_end(h, tmp, path);
}

static int load_bmp(const char *path)
{
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
    if (h < 0) return (int)h;
    uint32_t handle = (uint32_t)h;
    uint8_t hd[54];
    if (read_exact(handle, 0, hd, 54) < 54) { fs_close(handle); return RAT_EIO; }
    if (hd[0] != 'B' || hd[1] != 'M' || get_u16(hd + 28) != 24 || get_u32(hd + 30) != 0) {
        fs_close(handle); return RAT_EINVAL;
    }
    uint32_t offbits = get_u32(hd + 10);
    int32_t bw = (int32_t)get_u32(hd + 18), bh = (int32_t)get_u32(hd + 22);
    int topdown = bh < 0, H = bh < 0 ? -bh : bh;
    if (bw <= 0 || bw > LOAD_MAX_W || H <= 0 || H > 20000) { fs_close(handle); return RAT_EINVAL; }
    int rowbytes = bw * 3, pad = (4 - rowbytes % 4) % 4, stride = rowbytes + pad;
    if (stride > (int)sizeof io_buf) { fs_close(handle); return RAT_EINVAL; }
    img_w = bw > IMG_MAX ? IMG_MAX : bw; img_h = H > IMG_MAX ? IMG_MAX : H;
    cropped = bw > IMG_MAX || H > IMG_MAX;
    for (int i = 0; i < img_w * img_h; i++) img[i] = paper;
    for (int f = 0; f < H; f++) {
        int iy = topdown ? f : (H - 1 - f);
        if (iy < 0 || iy >= img_h) continue;
        if (read_exact(handle, offbits + (uint64_t)f * stride, io_buf, (uint32_t)stride) < stride) break;
        uint32_t *dst = &img[iy * img_w];
        int cols = bw < img_w ? bw : img_w;
        for (int x = 0; x < cols; x++) {
            uint8_t *p = &io_buf[x * 3];
            dst[x] = (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
        }
    }
    fs_close(handle);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* TGA (uncompressed true-colour)                                            */
/* ------------------------------------------------------------------------ */
static int save_tga(const char *path)
{
    char tmp[FS_PATH_MAX];
    int64_t h = save_begin(path, tmp);
    if (h < 0) return (int)h;
    uint8_t hd[18]; memset(hd, 0, sizeof(hd));
    hd[2] = 2; put_u16(hd + 12, img_w); put_u16(hd + 14, img_h); hd[16] = 24; hd[17] = 0x20;
    uint64_t off = 0;
    int64_t r = save_write(h, off, hd, sizeof(hd));
    if (r < 0) return save_drop(h, tmp, r);
    off += sizeof(hd);
    for (int iy = 0; iy < img_h; iy++) {
        const uint32_t *src = &img[iy * img_w]; int o = 0;
        for (int x = 0; x < img_w; x++) {
            uint32_t px = src[x];
            io_buf[o++] = (uint8_t)px; io_buf[o++] = (uint8_t)(px >> 8); io_buf[o++] = (uint8_t)(px >> 16);
        }
        r = save_write(h, off, io_buf, (size_t)o);
        if (r < 0) return save_drop(h, tmp, r);
        off += (uint64_t)o;
    }
    return save_end(h, tmp, path);
}

static int load_tga(const char *path)
{
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
    if (h < 0) return (int)h;
    uint32_t handle = (uint32_t)h;
    uint8_t hd[18];
    if (read_exact(handle, 0, hd, 18) < 18) { fs_close(handle); return RAT_EIO; }
    int idlen = hd[0], cmap = hd[1], type = hd[2];
    int bw = get_u16(hd + 12), bh = get_u16(hd + 14);
    int bpp = hd[16], topdown = (hd[17] & 0x20) != 0;
    if (type != 2 || cmap != 0 || (bpp != 24 && bpp != 32) ||
        bw <= 0 || bw > LOAD_MAX_W || bh <= 0 || bh > 20000) { fs_close(handle); return RAT_EINVAL; }
    int bytespp = bpp / 8, stride = bw * bytespp;
    if (stride > (int)sizeof io_buf) { fs_close(handle); return RAT_EINVAL; }
    uint64_t data = 18 + (uint64_t)idlen;
    img_w = bw > IMG_MAX ? IMG_MAX : bw; img_h = bh > IMG_MAX ? IMG_MAX : bh;
    cropped = bw > IMG_MAX || bh > IMG_MAX;
    for (int i = 0; i < img_w * img_h; i++) img[i] = paper;
    for (int f = 0; f < bh; f++) {
        int iy = topdown ? f : (bh - 1 - f);
        if (iy < 0 || iy >= img_h) continue;
        if (read_exact(handle, data + (uint64_t)f * stride, io_buf, (uint32_t)stride) < stride) break;
        uint32_t *dst = &img[iy * img_w];
        int cols = bw < img_w ? bw : img_w;
        for (int x = 0; x < cols; x++) {
            uint8_t *p = &io_buf[x * bytespp];
            dst[x] = (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
        }
    }
    fs_close(handle);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* ICO (a BMP-style DIB per image; we write/read one 32-bit image)           */
/* ------------------------------------------------------------------------ */
static int save_ico(const char *path)
{
    int xor_stride = img_w * 4;                         /* 32-bit, naturally aligned */
    int and_stride = ((img_w + 31) / 32) * 4;           /* 1 bpp, 4-byte aligned rows */
    uint32_t pixbytes = (uint32_t)xor_stride * img_h + (uint32_t)and_stride * img_h;
    uint32_t imgbytes = 40 + pixbytes;                  /* DIB header + data */
    char tmp[FS_PATH_MAX];
    int64_t h = save_begin(path, tmp);
    if (h < 0) return (int)h;

    uint8_t dir[22]; memset(dir, 0, sizeof(dir));
    put_u16(dir + 2, 1);                                /* type: icon */
    put_u16(dir + 4, 1);                                /* one image */
    dir[6] = img_w >= 256 ? 0 : (uint8_t)img_w;         /* 0 means 256 */
    dir[7] = img_h >= 256 ? 0 : (uint8_t)img_h;
    put_u16(dir + 10, 1); put_u16(dir + 12, 32);        /* planes, bpp */
    put_u32(dir + 14, imgbytes);                        /* bytes in resource */
    put_u32(dir + 18, 22);                              /* image offset */

    uint8_t bih[40]; memset(bih, 0, sizeof(bih));
    put_u32(bih + 0, 40); put_u32(bih + 4, img_w); put_u32(bih + 8, img_h * 2);  /* height doubled */
    put_u16(bih + 12, 1); put_u16(bih + 14, 32); put_u32(bih + 20, pixbytes);

    uint64_t off = 0;
    int64_t r = save_write(h, off, dir, sizeof(dir));
    if (r < 0) return save_drop(h, tmp, r);
    off += sizeof(dir);
    r = save_write(h, off, bih, sizeof(bih));
    if (r < 0) return save_drop(h, tmp, r);
    off += sizeof(bih);

    for (int iy = img_h - 1; iy >= 0; iy--) {           /* XOR colours, bottom-up BGRA */
        const uint32_t *src = &img[iy * img_w]; int o = 0;
        for (int x = 0; x < img_w; x++) {
            uint32_t px = src[x];
            io_buf[o++] = (uint8_t)px; io_buf[o++] = (uint8_t)(px >> 8);
            io_buf[o++] = (uint8_t)(px >> 16); io_buf[o++] = 0xFF;      /* opaque */
        }
        r = save_write(h, off, io_buf, (size_t)o);
        if (r < 0) return save_drop(h, tmp, r);
        off += (uint64_t)o;
    }
    memset(io_buf, 0, (size_t)and_stride);              /* AND mask: all opaque (0) */
    for (int iy = 0; iy < img_h; iy++) {
        r = save_write(h, off, io_buf, (size_t)and_stride);
        if (r < 0) return save_drop(h, tmp, r);
        off += (uint64_t)and_stride;
    }
    return save_end(h, tmp, path);
}

static int load_ico(const char *path)
{
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
    if (h < 0) return (int)h;
    uint32_t handle = (uint32_t)h;
    uint8_t dir[22];
    if (read_exact(handle, 0, dir, 22) < 22) { fs_close(handle); return RAT_EIO; }
    if (get_u16(dir + 2) != 1 || get_u16(dir + 4) < 1) { fs_close(handle); return RAT_EINVAL; }
    uint32_t imgoff = get_u32(dir + 18);

    uint8_t head[40];
    if (read_exact(handle, imgoff, head, 40) < 40) { fs_close(handle); return RAT_EIO; }
    if (head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' && head[3] == 'G') {
        fs_close(handle); return RAT_EINVAL;            /* PNG-in-ICO: no decoder */
    }
    if (get_u32(head + 0) != 40) { fs_close(handle); return RAT_EINVAL; }
    int bw = (int32_t)get_u32(head + 4);
    int bh2 = (int32_t)get_u32(head + 8);               /* colours + mask, so doubled */
    int bpp = get_u16(head + 14);
    int H = bh2 / 2;
    if ((bpp != 24 && bpp != 32) || bw <= 0 || bw > LOAD_MAX_W || H <= 0 || H > 20000) {
        fs_close(handle); return RAT_EINVAL;
    }
    int bytespp = bpp / 8, stride = ((bw * bytespp + 3) / 4) * 4;   /* rows 4-byte aligned */
    if (stride > (int)sizeof io_buf) { fs_close(handle); return RAT_EINVAL; }
    uint64_t data = imgoff + 40;                        /* XOR colours follow the header */
    img_w = bw > IMG_MAX ? IMG_MAX : bw; img_h = H > IMG_MAX ? IMG_MAX : H;
    cropped = bw > IMG_MAX || H > IMG_MAX;
    for (int i = 0; i < img_w * img_h; i++) img[i] = paper;
    for (int f = 0; f < H; f++) {
        int iy = H - 1 - f;                             /* bottom-up */
        if (iy < 0 || iy >= img_h) continue;
        if (read_exact(handle, data + (uint64_t)f * stride, io_buf, (uint32_t)stride) < stride) break;
        uint32_t *dst = &img[iy * img_w];
        int cols = bw < img_w ? bw : img_w;
        for (int x = 0; x < cols; x++) {
            uint8_t *p = &io_buf[x * bytespp];
            dst[x] = (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
        }
    }
    fs_close(handle);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* File commands                                                             */
/* ------------------------------------------------------------------------ */
static int has_ext(const char *path, const char *ext)
{
    size_t lp = strlen(path), le = strlen(ext);
    if (lp < le) return 0;
    const char *t = path + lp - le;
    for (size_t i = 0; i < le; i++) {
        char a = t[i], b = ext[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

static void pen_finish(void);

static void do_save(void)
{
    char path[FS_PATH_MAX], offer[FS_PATH_MAX];
    const char *home = rat_getenv("HOME");
    rat_snprintf(offer, sizeof offer, "%s/%s.bmp", home ? home : "/tmp", _("picture"));
    int d = gfx_save_file(".bmp,.tga,.ico", offer, path, sizeof path);
    if (d != 0) { note(d < 0 ? _("dialog error") : _("save cancelled")); draw_status(); return; }
    int r = has_ext(path, ".tga") ? save_tga(path)
          : has_ext(path, ".ico") ? save_ico(path) : save_bmp(path);
    if (r < 0) { rat_snprintf(status, sizeof(status), _("save failed %d"), r);
                 gfx_error(_("Could not save the image to that file.")); }
    else { note(_("saved")); changed = 0; }
    rat_printf("winpaint: save %s -> %d\n", path, r);
    draw_status();
}

/* Before the picture goes: 1 when it is saved, or may be lost. */
static int may_drop(void)
{
    pen_finish();
    return !changed || gfx_confirm(_("The picture has changes that are not saved. Go on without saving them?"));
}

static void do_load(void)
{
    char path[FS_PATH_MAX];
    if (!may_drop()) return;
    int d = gfx_open_file(".bmp,.tga,.ico", "/tmp", path, sizeof path);
    if (d != 0) { note(d < 0 ? _("dialog error") : _("load cancelled")); draw_status(); return; }
    int r = has_ext(path, ".tga") ? load_tga(path)
          : has_ext(path, ".ico") ? load_ico(path) : load_bmp(path);
    if (r < 0) { rat_snprintf(status, sizeof(status), _("load failed %d"), r);
                 gfx_error(_("Could not open that image file.")); }
    else { note(cropped ? _("too large: only a part was loaded") : _("loaded")); changed = 0; view_x = view_y = 0; zoom = fit_zoom(); }
    rat_printf("winpaint: load %s -> %d\n", path, r);
    redraw_canvas(); draw_toolbar();
}

/* ------------------------------------------------------------------------ */
/* The clipboard                                                             */
/* ------------------------------------------------------------------------ */
static uint8_t clip_px[IMG_MAX * IMG_MAX * 4];      /* RGBA */

static void do_copy(void)
{
    for (int i = 0; i < img_w * img_h; i++) {
        clip_px[i * 4 + 0] = (uint8_t)(img[i] >> 16);
        clip_px[i * 4 + 1] = (uint8_t)(img[i] >> 8);
        clip_px[i * 4 + 2] = (uint8_t)img[i];
        clip_px[i * 4 + 3] = 255;
    }
    int64_t r = clip_set_image(clip_px, (uint32_t)img_w, (uint32_t)img_h, 0);
    note(r < 0 ? _("not copied") : _("copied"));
    draw_status();
}

/* The clipboard's picture over ours, at the corner in view; the canvas
   grows for it. One larger than a canvas can be is made smaller first:
   each pixel the average of those it stands for. */
static void do_paste(void)
{
    struct clip_data d;
    if (clip_open(&d, CLIP_KIND_IMAGE) != CLIP_KIND_IMAGE) {
        note(_("no picture to paste"));
        draw_status();
        return;
    }
    int sw = (int)d.info.width, sh = (int)d.info.height, big = sw > sh ? sw : sh;
    int w = sw, h = sh;
    if (big > IMG_MAX) {
        w = (int)((int64_t)sw * IMG_MAX / big);
        h = (int)((int64_t)sh * IMG_MAX / big);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int x0 = (int)((int64_t)x * sw / w), x1 = (int)((int64_t)(x + 1) * sw / w);
            int y0 = (int)((int64_t)y * sh / h), y1 = (int)((int64_t)(y + 1) * sh / h);
            uint64_t c[3] = { 0, 0, 0 }, a = 0, n = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    const uint8_t *p = d.pixels + ((size_t)yy * sw + xx) * 4;
                    for (int k = 0; k < 3; k++) c[k] += (uint64_t)p[k] * p[3];
                    a += p[3];
                }
            uint8_t *q = clip_px + ((size_t)y * w + x) * 4;
            for (int k = 0; k < 3; k++) q[k] = (uint8_t)(a ? c[k] / a : 0);
            q[3] = (uint8_t)(a / n);
        }
    clip_close(&d);

    pen_finish();
    int ox = view_x, oy = view_y;
    if (ox + w > IMG_MAX) ox = IMG_MAX - w;
    if (oy + h > IMG_MAX) oy = IMG_MAX - h;
    if (ox + w > img_w || oy + h > img_h)
        resize_canvas(ox + w > img_w ? ox + w : img_w, oy + h > img_h ? oy + h : img_h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *p = clip_px + ((size_t)y * w + x) * 4;
            uint32_t *q = &img[(oy + y) * img_w + ox + x], v = 0;
            for (int k = 0; k < 3; k++) {
                uint32_t under = *q >> (16 - 8 * k) & 0xFF;
                v = v << 8 | (p[k] * p[3] + under * (255u - p[3]) + 127) / 255;
            }
            *q = v;
        }
    changed = 1;
    note(big > IMG_MAX ? _("pasted, made smaller to fit") : _("pasted"));
    redraw_canvas(); draw_toolbar();
}

/* ------------------------------------------------------------------------ */
/* The menu                                                                  */
/* ------------------------------------------------------------------------ */
static void save_under(int x, int y, int w, int h)
{
    for (int r = 0; r < h; r++)
        memcpy(&menu_save[r * w], &win.pixels[(uint64_t)(y + r) * win.width + x], (size_t)w * 4);
}
static void restore_under(int x, int y, int w, int h)
{
    for (int r = 0; r < h; r++)
        memcpy(&win.pixels[(uint64_t)(y + r) * win.width + x], &menu_save[r * w], (size_t)w * 4);
    gfx_damage(&win, x, y, w, h);
}

static int bar_hit(int x)
{ for (int i = 0; i < N_MENUS; i++) if (x >= menus[i].x && x < menus[i].x + menus[i].w) return i; return -1; }

/* The bar's titles side by side, each as wide as its (translated) name. */
static void layout_menus(void)
{
    int x = 4;
    for (int i = 0; i < N_MENUS; i++) {
        menus[i].x = x;
        menus[i].w = gfx_text_width(&win, _(menus[i].name), 2) + 16;
        if (menus[i].w < 48) menus[i].w = 48;
        x += menus[i].w;
    }
}

/* A dropdown's width: its longest item and shortcut, 120 to MENU_W_MAX. */
static int menu_width(const struct menu_def *m)
{
    int w = 120;
    for (int i = 0; i < m->n; i++) {
        if (m->items[i].act == ACT_SEP) continue;
        int iw = gfx_text_width(&win, _(m->items[i].label), 2) + 20
               + (m->items[i].sc[0] ? gfx_text_width(&win, m->items[i].sc, 2) + 16 : 0);
        if (iw > w) w = iw;
    }
    return w < MENU_W_MAX ? w : MENU_W_MAX;
}

static void draw_drop(const struct menu_def *m, int dx, int dy, int dh, int hover)
{
    int fw = T.outlined ? T.line : 1;
    gfx_fill(&win, dx, dy, MENU_W, dh, T.menu);
    ui_outline(&win, dx, dy, MENU_W, dh, fw, T.outlined ? T.ink : 0x20262E);
    for (int i = 0; i < m->n; i++) {
        int iy = dy + MPAD + i * ITEM_H;
        if (m->items[i].act == ACT_SEP) {
            gfx_fill(&win, dx + 4, iy + ITEM_H / 2, MENU_W - 8, 1, T.rule); continue;
        }
        int hot = i == hover;
        if (hot) gfx_fill(&win, dx + fw, iy, MENU_W - 2 * fw, ITEM_H, T.menu_hover);
        gfx_text(&win, dx + 10, iy + 2, _(m->items[i].label), hot ? T.onsel : T.menu_text, 2);
        if (m->items[i].sc[0])
            gfx_text(&win, dx + MENU_W - 10 - (int)strlen(m->items[i].sc) * 8, iy + 2,
                     m->items[i].sc, hot ? T.onsel : T.dim, 2);
    }
}

static int run_menu(int mi)
{
    const struct menu_def *m = &menus[mi];
    cur_menu_w = menu_width(m);
    int dx = menus[mi].x, dy = MENU_H, dh = m->n * ITEM_H + 2 * MPAD;
    save_under(dx, dy, MENU_W, dh);
    draw_bar(mi);
    int hover = -1, act = 0;
    draw_drop(m, dx, dy, dh, hover);
    gfx_show(&win);
    for (;;) {
        struct gfx_event ev; gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_CLOSE) { quit = 1; break; }
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed && ev.key.scancode == 0x01) break;
        if (ev.type == WIN_EVENT_MOUSE) {
            int i = -1;
            if (ev.x >= dx && ev.x < dx + MENU_W && ev.y >= dy + MPAD) {
                int row = (ev.y - dy - MPAD) / ITEM_H;
                if (row >= 0 && row < m->n && m->items[row].act != ACT_SEP) i = row;
            }
            if (ev.kind == WIN_MOUSE_MOVE) {
                if (i != hover) { hover = i; draw_drop(m, dx, dy, dh, hover); gfx_show(&win); }
            } else if (ev.kind == WIN_MOUSE_PRESS) {
                if (i >= 0) act = m->items[i].act;
                break;
            }
        }
    }
    restore_under(dx, dy, MENU_W, dh);
    draw_bar(-1);
    return act;
}

static void pen_finish(void) { if (pen_active) { preview_clear(); flush_img(); pen_active = 0; } }

static void do_custom_size(void)
{
    char buf[32];
    if (gfx_input(_("Canvas size (W x H):"), "", buf, sizeof buf) != 0)
        return;
    int w = 0, h = 0; const char *p = buf;
    while (*p >= '0' && *p <= '9') w = w * 10 + (*p++ - '0');
    while (*p && (*p < '0' || *p > '9')) p++;
    while (*p >= '0' && *p <= '9') h = h * 10 + (*p++ - '0');
    if (w > 0 && h > 0) { resize_canvas(w, h); note(_("resized")); draw_status(); }
}

static void do_action(int act)
{
    switch (act) {
    case ACT_OPEN:  do_load(); break;
    case ACT_SAVE:  do_save(); break;
    case ACT_CLEAR:
        for (int i = 0; i < img_w * img_h; i++) img[i] = paper;
        changed = 1; render_view(); note(_("cleared")); draw_status(); break;
    case ACT_INK: { uint32_t c = ink;
        if (gfx_pick_color(ink, &c) == 0) { ink = c; note(_("ink set")); draw_status(); } break; }
    case ACT_COPY:  do_copy(); break;
    case ACT_PASTE: do_paste(); break;
    case ACT_CLOSE: quit = 1; break;
    case ACT_SZ16:  resize_canvas(16, 16);   draw_status(); break;
    case ACT_SZ32:  resize_canvas(32, 32);   draw_status(); break;
    case ACT_SZ48:  resize_canvas(48, 48);   draw_status(); break;
    case ACT_SZ64:  resize_canvas(64, 64);   draw_status(); break;
    case ACT_SZ128: resize_canvas(128, 128); draw_status(); break;
    case ACT_SZ256: resize_canvas(256, 256); draw_status(); break;
    case ACT_SZCUSTOM: do_custom_size(); break;
    }
}

/* ------------------------------------------------------------------------ */
/* The tool panel                                                            */
/* ------------------------------------------------------------------------ */
static int brush_r(void) { return brush_px / 2; }

static void toolbar_click(int x, int y)
{
    for (int i = 0; i < N_TOOLS; i++) {
        int by = VY + 4 + i * TB_BTN;
        if (x >= TB_X && x < TB_X + TB_W && y >= by && y < by + TB_BTN - 3) {
            pen_finish(); tool = tools[i].tool; draw_toolbar(); draw_bar(-1); return;
        }
    }
    for (int s = 0; s < 4; s++) {
        int bx = TB_X + (s % 2) * 18, by = SIZE_Y + (s / 2) * 18;
        if (x >= bx && x < bx + 16 && y >= by && y < by + 16) {
            brush_px = sizes[s]; draw_toolbar(); draw_bar(-1); return;
        }
    }
    if (y >= ZOOM_Y && y < ZOOM_Y + 16) {
        if (x >= TB_X && x < TB_X + 16) { set_zoom(zoom / 2); return; }
        if (x >= TB_X + 18 && x < TB_X + 34) { set_zoom(zoom * 2); return; }
    }
    if (y >= ZOOM_Y + 18 && y < ZOOM_Y + 33 && x >= TB_X && x < TB_X + 34)
        set_zoom(fit_zoom());
}

/* ------------------------------------------------------------------------ */
/* Input routing                                                             */
/* ------------------------------------------------------------------------ */
static int in_view(int x, int y) { return x >= VX && x < VX + VW && y >= VY && y < VY + VH; }

enum { D_NONE, D_SCROLL_V, D_SCROLL_H };
static int drag_mode;

static void scroll_to(int x, int y)
{
    if (drag_mode == D_SCROLL_V) { view_y = view_max_y() * (y - VY) / (VH ? VH : 1); clamp_view(); }
    else                         { view_x = view_max_x() * (x - VX) / (VW ? VW : 1); clamp_view(); }
    render_view(); draw_scrollbars();
}

static void canvas_press(int x, int y, int buttons)
{
    int ix = view_x + (x - VX) / zoom, iy = view_y + (y - VY) / zoom, r = brush_r();
    if (buttons & INPUT_BUTTON_RIGHT) {
        if (tool == T_PATH) pen_finish();
        return;
    }
    painting = 1;
    switch (tool) {
    case T_BRUSH:  last_ix = ix; last_iy = iy; istamp(ix, iy, r, ink);   flush_img(); break;
    case T_ERASER: last_ix = ix; last_iy = iy; istamp(ix, iy, r, paper); flush_img(); break;
    case T_BUCKET: bucket(ix, iy, ink); flush_img(); break;
    case T_RECT:
    case T_CIRCLE: shaping = 1; sh_x0 = ix; sh_y0 = iy; outline_n = 0; break;
    case T_PATH: {
        uint64_t now = gfx_event_ms();
        if (pen_active && now - last_click_ms < 400) { pen_finish(); }
        else {
            if (pen_active) { preview_clear(); draw_seg(pen_lx, pen_ly, ix, iy, ink); flush_img(); }
            else pen_active = 1;
            pen_lx = ix; pen_ly = iy;
        }
        last_click_ms = now;
        break;
    }
    }
}

static void canvas_drag(int x, int y)
{
    if (!painting) return;                  /* the press was on a menu or a tool */
    int ix = view_x + (x - VX) / zoom, iy = view_y + (y - VY) / zoom, r = brush_r();
    if (tool == T_BRUSH)  { brush_to(ix, iy, ink, r);   flush_img(); }
    else if (tool == T_ERASER) { brush_to(ix, iy, paper, r); flush_img(); }
    else if (tool == T_RECT && shaping) {
        preview_clear(); preview = 1; draw_rect(sh_x0, sh_y0, ix, iy, ink); preview = 0; flush_img();
    } else if (tool == T_CIRCLE && shaping) {
        preview_clear(); preview = 1; draw_ellipse(sh_x0, sh_y0, ix, iy, ink); preview = 0; flush_img();
    }
}

int main(int argc, char **argv)
{
    uint64_t arg0 = 0;
    if (argc > 1)
        for (const char *p = argv[1]; *p >= '0' && *p <= '9'; p++)
            arg0 = arg0 * 10 + (uint64_t)(*p - '0');
    ink = inks[arg0 & 1];
    paper = papers[arg0 & 1];
    ui_theme_load(&T);
    for (int i = 0; i < img_w * img_h; i++) img[i] = paper;

    /* Its words: the pack's own catalogs (domain = the pack's name). */
    bindtextdomain("paint", "/apps/paint/locale");
    textdomain("paint");
    char title[64]; rat_snprintf(title, sizeof(title), _("Paint %lu"), arg0 + 1);
    int r = gfx_open(&win, WIDTH, HEIGHT, title);
    if (r < 0) { rat_printf("no window: error %d\n", r); return 1; }
    layout_menus();

    draw_header();
    draw_toolbar();
    render_view();
    draw_scrollbars();
    draw_status();
    gfx_show(&win);
    rat_printf("window %u open\n", win.id);

    for (;;) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        switch (ev.type) {
        case WIN_EVENT_MOUSE: {
            int x = ev.x, y = ev.y;
            if (ev.kind == WIN_MOUSE_RELEASE) {
                if (shaping) {
                    int ix = view_x + (x - VX) / zoom, iy = view_y + (y - VY) / zoom;
                    preview_clear();
                    if (tool == T_CIRCLE) draw_ellipse(sh_x0, sh_y0, ix, iy, ink);
                    else                  draw_rect(sh_x0, sh_y0, ix, iy, ink);
                    shaping = 0; flush_img();
                }
                painting = 0;
                drag_mode = D_NONE;
                break;
            }
            if (ev.kind == WIN_MOUSE_PRESS) {
                if (y < MENU_H) {
                    if (ev.buttons & INPUT_BUTTON_LEFT) { int mi = bar_hit(x); if (mi >= 0) do_action(run_menu(mi)); }
                    break;
                }
                if (x < TOOLBAR_W && y >= MENU_H && y < TEXT_Y) {
                    if (ev.buttons & INPUT_BUTTON_LEFT) toolbar_click(x, y);
                    break;
                }
                if (x >= VX + VW && x < VX + VW + SB && y >= VY && y < VY + VH) {
                    drag_mode = D_SCROLL_V; scroll_to(x, y); break;      /* vertical bar */
                }
                if (y >= VY + VH && y < VY + VH + SB && x >= VX && x < VX + VW) {
                    drag_mode = D_SCROLL_H; scroll_to(x, y); break;      /* horizontal bar */
                }
                if (in_view(x, y))
                    canvas_press(x, y, ev.buttons);
            } else if (ev.kind == WIN_MOUSE_MOVE && (ev.buttons & INPUT_BUTTON_LEFT)) {
                if (drag_mode) scroll_to(x, y);
                else canvas_drag(x, y);
            }
            break;
        }
        case WIN_EVENT_KEY:
            if (!ev.key.pressed) break;
            if (ev.key.modifiers & INPUT_MOD_CTRL) {
                if (ev.key.scancode == 0x1F) do_action(ACT_SAVE);       /* S */
                else if (ev.key.scancode == 0x18) do_action(ACT_OPEN);  /* O */
                else if (ev.key.scancode == 0x25) do_action(ACT_INK);   /* K */
                else if (ev.key.scancode == 0x2E) do_action(ACT_COPY);  /* C */
                else if (ev.key.scancode == 0x2F) do_action(ACT_PASTE); /* V */
                else if (ev.key.scancode == 0x0D) set_zoom(zoom * 2);    /* = / + */
                else if (ev.key.scancode == 0x0C) set_zoom(zoom / 2);    /* - */
                break;
            }
            if (ev.key.scancode == 0x1C || ev.key.scancode == 0x01)     /* Enter / Esc */
                pen_finish();
            break;
        case WIN_EVENT_LOOK:                    /* the session's theme changed */
            ui_theme_use(&T, ev.theme);
            draw_header(); draw_toolbar(); render_view(); draw_scrollbars(); draw_status();
            break;
        case WIN_EVENT_CLOSE:
            quit = 1;
            break;
        }
        gfx_show(&win);
        if (quit && !may_drop()) quit = 0;
        if (quit) { rat_printf("window %u closed\n", win.id); gfx_close(&win); return 0; }
    }
}
