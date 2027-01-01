/*
 * lept2dtest - liblept2d.so and libtextlayout.so: areas whose coverage is
 * known, strokes, clips, colours, pictures, letters; lines broken, divided,
 * aligned; places found again. Whole scenes are compared by a checksum,
 * with one thread and with four.
 *
 *   lept2dtest [-w PREFIX] [FONTDIR HYPHDIR]
 *
 * -w: write the scenes as PREFIX1.ppm, ... to look at. When a scene
 * changes on purpose, put the checksum the test prints into `scenes`.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "textlayout.h"

static int failures;
static const char *write_to;
static TlFonts *fonts;

static void check(int ok, const char *what)
{
    printf("lept2dtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static uint32_t pixel(const L2dSurface *s, int x, int y) { return s->pixels[y * s->stride + x]; }
static int near(uint32_t a, uint32_t b, int by)
{
    for (int i = 0; i < 32; i += 8)
        if (abs((int)(a >> i & 255) - (int)(b >> i & 255)) > by)
            return 0;
    return 1;
}

/* How many pixels' worth of black there is. */
static double ink(const L2dSurface *s)
{
    double sum = 0;
    for (int i = 0; i < s->width * s->height; i++)
        sum += 255 - (s->pixels[i] & 255);
    return sum / 255;
}

/* ---- Known answers ------------------------------------------------------------- */

static void areas(void)
{
    L2dSurface *s = l2d_surface_new(100, 100);
    L2dCanvas *c = l2d_canvas_new(s);
    L2dPath *p = l2d_path_new();
    L2dPaint black = l2d_color(0xFF000000);
#define CLEAR() (l2d_surface_fill(s, 0xFFFFFFFF), l2d_path_reset(p))
    CLEAR();
    l2d_fill_rect(c, 10.5, 20.25, 30, 10, 0xFF000000);
    check(fabs(ink(s) - 300) < 0.5 && pixel(s, 20, 25) == 0xFF000000 && near(pixel(s, 10, 25), 0xFF808080, 1) &&
              near(pixel(s, 20, 20), 0xFF404040, 1) && pixel(s, 9, 25) == 0xFFFFFFFF,
          "a rectangle between pixels covers its part of each");
    CLEAR();
    l2d_path_ellipse(p, 50, 50, 40, 20);
    l2d_fill(c, p, L2D_NONZERO, &black);
    check(fabs(ink(s) - M_PI * 800) < 4, "an ellipse has its area");
    CLEAR();
    l2d_path_rect(p, 10, 10, 40, 40);
    l2d_path_rect(p, 20, 20, 20, 20);
    l2d_fill(c, p, L2D_EVENODD, &black);
    int ok = fabs(ink(s) - 1200) < 0.01;
    CLEAR();
    l2d_path_rect(p, 10, 10, 40, 40);
    l2d_path_rect(p, 20, 20, 20, 20);
    l2d_fill(c, p, L2D_NONZERO, &black);
    check(ok && fabs(ink(s) - 1600) < 0.01, "even-odd leaves the hole, non-zero fills it");
    CLEAR();
    l2d_path_rect(p, -1e9, 40, 2e9, 10);
    l2d_path_move(p, NAN, 1);
    l2d_fill(c, p, L2D_NONZERO, &black);
    check(fabs(ink(s) - 1000) < 0.01, "far outside the surface and not a number");

    static const struct { int cap, join; double closed, area; const char *what; } k[] = {
        { L2D_BUTT, L2D_MITER, 0, 500, "a stroke with its ends cut off" },
        { L2D_SQUARE, L2D_MITER, 0, 600, "square ends" },
        { L2D_ROUND_CAP, L2D_MITER, 0, 500 + M_PI * 25, "round ends" },
        { L2D_BUTT, L2D_MITER, 1, 2000, "a closed one: sharp corners" },
        { L2D_BUTT, L2D_BEVEL, 1, 1950, "corners cut off" },
        { L2D_BUTT, L2D_ROUND_JOIN, 1, 1900 + M_PI * 25, "round corners" },
    };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) {
        L2dStroke how = { .width = 10, .cap = k[i].cap, .join = k[i].join };
        CLEAR();
        if (k[i].closed) {
            l2d_path_rect(p, 25, 25, 50, 50);
        } else {
            l2d_path_move(p, 25, 50);
            l2d_path_line(p, 75, 50);
        }
        l2d_stroke(c, p, &how, &black);
        check(fabs(ink(s) - k[i].area) < 1.5, k[i].what);
    }
    CLEAR();
    L2dStroke dash = { .width = 4, .dash = { 6, 4 }, .ndash = 2, .dash_phase = 3 };
    l2d_path_move(p, 10, 50);
    l2d_path_line(p, 60, 50);
    l2d_stroke(c, p, &dash, &black);
    check(fabs(ink(s) - 120) < 0.5 && pixel(s, 12, 50) == 0xFF000000 && pixel(s, 14, 50) == 0xFFFFFFFF &&
              pixel(s, 18, 50) == 0xFF000000,
          "dashes, begun in the middle of one");
    CLEAR();
    L2dStroke dots = { .width = 6, .cap = L2D_ROUND_CAP, .dash = { 0, 10 }, .ndash = 2 };
    l2d_path_move(p, 10, 50);
    l2d_path_line(p, 55, 50);
    l2d_stroke(c, p, &dots, &black);
    check(fabs(ink(s) - 5 * M_PI * 9) < 1.5 && pixel(s, 10, 50) == 0xFF000000 && pixel(s, 15, 50) == 0xFFFFFFFF,
          "dots, the first where the line begins");

    l2d_surface_fill(s, 0xFFFFFFFF);
    l2d_save(c);
    l2d_path_reset(p);
    l2d_path_ellipse(p, 50, 50, 30, 30);
    l2d_clip(c, p, L2D_NONZERO);
    l2d_clip_rect(c, 50, 0, 50, 100);
    l2d_fill_rect(c, 0, 0, 100, 100, 0xFF000000);
    l2d_restore(c);
    ok = fabs(ink(s) - M_PI * 450) < 3 && pixel(s, 49, 50) == 0xFFFFFFFF && pixel(s, 50, 50) == 0xFF000000;
    l2d_fill_rect(c, 0, 0, 10, 10, 0xFF000000);
    check(ok && pixel(s, 5, 5) == 0xFF000000, "a clip in a clip, and none after l2d_restore");

    l2d_surface_fill(s, 0xFFFFFFFF);
    l2d_fill_rect(c, 0, 0, 10, 10, 0x80FF0000);
    ok = near(pixel(s, 5, 5), 0xFFFF7F7F, 1);
    l2d_set_alpha(c, 0.5);
    l2d_fill_rect(c, 20, 0, 10, 10, 0xFF0000FF);
    l2d_set_alpha(c, 1);
    ok = ok && near(pixel(s, 25, 5), 0xFF7F7FFF, 1);
    l2d_set_blend(c, L2D_MULTIPLY);
    l2d_fill_rect(c, 20, 0, 10, 10, 0xFFFF8000);
    l2d_set_blend(c, L2D_NORMAL);
    check(ok && near(pixel(s, 25, 5), 0xFF7F4000, 2), "transparency, the canvas's alpha, multiply");

    L2dStop two[] = { { 0, 0xFF000000 }, { 1, 0xFFFFFFFF } };
    L2dPaint ramp = { .kind = L2D_LINEAR, .x0 = 0, .x1 = 100, .stops = two, .nstops = 2 };
    l2d_path_reset(p);
    l2d_path_rect(p, 0, 0, 100, 100);
    l2d_fill(c, p, L2D_NONZERO, &ramp);
    check(near(pixel(s, 0, 9), 0xFF010101, 2) && near(pixel(s, 50, 9), 0xFF808080, 2) &&
              near(pixel(s, 99, 9), 0xFFFEFEFE, 2),
          "a gradient");

    uint8_t four[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 0, 0, 0, 0 }, back[16];
    L2dSurface *pic = l2d_surface_from_rgba(four, 2, 2);
    l2d_surface_to_rgba(pic, back);
    l2d_surface_fill(s, 0xFFFFFFFF);
    l2d_image(c, pic, 10, 10, 2, 2);
    ok = !memcmp(four, back, 16) && pixel(s, 10, 10) == 0xFFFF0000 && pixel(s, 11, 10) == 0xFF00FF00 &&
         pixel(s, 10, 11) == 0xFF0000FF && pixel(s, 11, 11) == 0xFFFFFFFF && pixel(s, 12, 10) == 0xFFFFFFFF;
    l2d_save(c);
    l2d_translate(c, 40, 40);
    l2d_rotate(c, M_PI / 2);
    l2d_image(c, pic, 0, 0, 20, 20);
    l2d_restore(c);
    check(ok && near(pixel(s, 38, 41), 0xFFFF0000, 2) && near(pixel(s, 38, 58), 0xFF00FF00, 2),
          "a picture at its size, and turned");
    l2d_surface_free(pic);
    pic = l2d_surface_new(200, 200);
    for (int i = 0; i < 40000; i++)
        pic->pixels[i] = (i + i / 200) & 1 ? 0xFF000000 : 0xFFFFFFFF;
    l2d_image(c, pic, 0, 0, 50, 50);
    check(near(pixel(s, 25, 25), 0xFF808080, 2), "a picture made smaller is the mean of its pixels");
    l2d_surface_free(pic);

    L2dMatrix m = l2d_multiply(l2d_multiply(l2d_scaling(2, 3), l2d_rotation(0.7)), l2d_translation(5, 6)), inv;
    double x = 7, y = -4;
    l2d_apply(m, &x, &y);
    ok = l2d_invert(m, &inv) == 0;
    l2d_apply(inv, &x, &y);
    check(ok && fabs(x - 7) < 1e-9 && fabs(y + 4) < 1e-9 && l2d_invert(l2d_scaling(0, 1), &inv) != 0,
          "transforms and back");
    l2d_path_free(p);
    l2d_canvas_free(c);
    l2d_surface_free(s);
}

/* ---- Text ------------------------------------------------------------------------- */

static void breaks_are(const char *text, const char *want)
{
    uint8_t at[256];
    char got[512], what[700];
    size_t n = strlen(text), k = 0;
    tl_breaks(text, n, at);
    for (size_t i = 0; i < n; i++) {
        if (at[i])
            got[k++] = at[i] == 2 ? '!' : '|';
        got[k++] = text[i] == '\n' ? '~' : text[i];
    }
    got[k] = '\0';
    snprintf(what, sizeof what, "breaks: %s%s%s", got, strcmp(got, want) ? " expected " : "", strcmp(got, want) ? want : "");
    check(!strcmp(got, want), what);
}

static void hyphens_are(const char *lang, const char *word, const char *want)
{
    uint8_t at[128];
    char got[256], what[600];
    size_t n = strlen(word), k = 0;
    int r = tl_hyphenate(lang, word, n, at);
    for (size_t i = 0; i < n; i++) {
        if (at[i])
            got[k++] = '-';
        got[k++] = word[i];
    }
    got[k] = '\0';
    snprintf(what, sizeof what, "%s: %s", lang, r ? "no patterns" : got);
    check(want ? !r && !strcmp(got, want) : r != 0, what);
}

static void layout(void)
{
    TlStyle style = { .family = "DejaVu Sans", .size = 10, .color = 0xFF000000 };
    TlText *t = tl_new(fonts, &style);
    tl_add(t, "one two three\nfour\n", NULL);
    int n = tl_layout(t, NULL, 1000);
    const TlLine *a = tl_line(t, 0), *b = tl_line(t, 1);
    check(n == 3 && a->start == 0 && a->end == 14 && b->end == 19 && tl_line(t, 2)->start == 19 && !tl_line(t, 3) &&
              fabs(tl_height(t) - 3 * a->height) < 1e-6 && a->baseline > 0 && a->baseline < a->height,
          "line ends, and the empty line after the last");
    double most, least;
    tl_natural_width(t, &most, &least);
    L2dFont *f = tl_fonts_find(fonts, "DejaVu Sans", 0, 0, NULL);
    check(fabs(most - l2d_text_width(f, 10, "one two three")) < 0.01 && fabs(least - l2d_text_width(f, 10, "three")) < 0.01,
          "the widest line, the longest word");
    n = tl_layout(t, NULL, least + 0.1);
    check(n == 5 && tl_line(t, 1)->start == 4 && tl_line(t, 2)->start == 8, "broken between words");
    check(tl_layout(t, NULL, 1) == 16, "a width for one letter");
    TlFormat right = { .align = TL_RIGHT }, center = { .align = TL_CENTER, .left = 10 }, both = { .align = TL_JUSTIFY };
    double w = l2d_text_width(f, 10, "one two"), x, y, h;
    tl_layout(t, &right, w + 5);
    int ok = fabs(tl_line(t, 0)->x - 5) < 0.01;
    tl_layout(t, &center, w + 20);
    ok = ok && fabs(tl_line(t, 0)->x - 15) < 0.01;
    tl_layout(t, &both, w + 5);
    tl_caret(t, 4, &x, &y, &h);
    check(ok && fabs(x - l2d_text_width(f, 10, "one ") - 5) < 0.01 && tl_line(t, 1)->x == 0,
          "right, centred, justified");
    tl_free(t);

    TlStyle words = style;
    words.lang = "hu";
    t = tl_new(fonts, &words);
    tl_add(t, "megszentségteleníthetetlenségeskedéseitekért", NULL);
    n = tl_layout(t, NULL, 100);
    ok = n > 2;
    for (int i = 0; i < n; i++)
        ok = ok && tl_line(t, i)->hyphen == (i < n - 1) && tl_line(t, i)->width <= 100.01;
    check(ok, "a long word is divided");
    tl_free(t);

    t = tl_new(fonts, &style);
    TlTab stops[] = { { 100, TL_TAB_RIGHT, '.' }, { 200, TL_TAB_DECIMAL, 0 } };
    TlFormat tabs = { .tabs = stops, .ntabs = 2 };
    tl_add(t, "a\t12\t3.50\tz", NULL);
    tl_layout(t, &tabs, 400);
    double x12, point, z;
    tl_caret(t, 4, &x12, &y, &h);
    tl_caret(t, 6, &point, &y, &h);
    tl_caret(t, 10, &z, &y, &h);
    check(fabs(x12 - 100) < 0.01 && fabs(point - 200) < 0.01 && fabs(z - 216) < 0.01, "tab stops: right, decimal, then each 36");
    tl_free(t);

    int fake;
    L2dFont *mono = tl_fonts_find(fonts, "Courier New", 1, 0, &fake);
    ok = mono && !strcmp(l2d_font_family(mono), "DejaVu Sans Mono") && fake == TL_FAKE_BOLD;
    L2dFont *serif = tl_fonts_find(fonts, "Times New Roman", 1, 1, &fake);
    check(ok && serif && !strcmp(l2d_font_family(serif), "DejaVu Serif") && !fake && l2d_font_bold(serif) &&
              l2d_font_italic(serif),
          "fonts for Courier New and Times New Roman");
}

/* ---- Scenes ------------------------------------------------------------------------- */

static void green_box(void *data, L2dCanvas *c, double x, double y, double w, double h)
{
    (void)data;
    l2d_fill_rect(c, x, y, w, h, 0xFF40A060);
}

static TlText *page(void)
{
    TlStyle b = { .family = "DejaVu Serif", .size = 13, .color = 0xFF101010, .lang = "hu" };
    TlStyle bold = b, italic = b, link = b, code = b, up = b, gone = b;
    TlText *t = tl_new(fonts, &b);
    bold.bold = italic.italic = link.underline = gone.strike = gone.italic = code.bold = 1;
    link.color = 0xFF1040C0;
    link.link = "https://example.org/";
    code.family = "Courier New";
    code.background = 0xFFFFF0A0;
    up.size = 8;
    up.rise = 5;
    gone.family = "Arial";
    for (int i = 0; i < 6; i++) {
        tl_add(t, "Árvíztűrő tükörfúrógép: megszentségteleníthetetlenségeskedéseitekért ", NULL);
        tl_add(t, "félkövér szavai", &bold);
        tl_add(t, " és ", NULL);
        tl_add(t, "dőlt betűi", &italic);
        tl_add(t, " mellett ", NULL);
        tl_add(t, "hivatkozás is van", &link);
        tl_add(t, ", kép: ", NULL);
        tl_add_object(t, 30, 18, 3, green_box, NULL);
        tl_add(t, ", ", NULL);
        tl_add(t, "rögzített szélesség", &code);
        tl_add(t, ", x", NULL);
        tl_add(t, "2", &up);
        tl_add(t, " és ", NULL);
        tl_add(t, "áthúzott dőlt", &gone);
        tl_add(t, i & 1 ? ".\n" : ". ", NULL);
    }
    return t;
}

static void scene(L2dCanvas *c, int k)
{
    if (k == 0) {
        L2dStop st[] = { { 0, 0xFFFFD000 }, { 0.5, 0xFFE02060 }, { 1, 0x803060FF } };
        L2dPaint lin = { .kind = L2D_LINEAR, .x0 = 20, .x1 = 480, .y1 = 100, .stops = st, .nstops = 3 };
        L2dPaint rad = { .kind = L2D_RADIAL, .x0 = 120, .y0 = 250, .radius = 90, .stops = st, .nstops = 3 };
        L2dPaint blue = l2d_color(0x902040C0);
        L2dPath *p = l2d_path_new();
        l2d_path_rect(p, 20, 20, 460, 100);
        l2d_fill(c, p, L2D_NONZERO, &lin);
        l2d_path_reset(p);
        l2d_path_ellipse(p, 120, 250, 90, 90);
        l2d_fill(c, p, L2D_NONZERO, &rad);
        for (int j = 0; j < 3; j++) {
            L2dStroke how = { .width = 18, .cap = j, .join = j };
            l2d_path_reset(p);
            l2d_path_move(p, 240 + j * 90, 330);
            l2d_path_line(p, 270 + j * 90, 190);
            l2d_path_line(p, 300 + j * 90, 330);
            l2d_stroke(c, p, &how, &blue);
        }
        L2dStroke dots = { .width = 5, .cap = L2D_ROUND_CAP, .dash = { 0, 9 }, .ndash = 2 };
        l2d_path_reset(p);
        l2d_path_move(p, 20, 420);
        l2d_path_cubic(p, 150, 300, 300, 540, 480, 400);
        l2d_stroke(c, p, &dots, &blue);
        l2d_set_blend(c, L2D_MULTIPLY);
        for (int j = 0; j < 3; j++) {
            static const uint32_t inks[] = { 0xFF00FFFF, 0xFFFF00FF, 0xFFFFFF00 };
            L2dPaint one = l2d_color(inks[j]);
            l2d_path_reset(p);
            l2d_path_ellipse(p, 400 + 25 * (j - 1), 470 + 20 * (j & 1), 35, 35);
            l2d_fill(c, p, L2D_NONZERO, &one);
        }
        l2d_path_free(p);
    } else {
        TlText *t = page();
        TlFormat f = { .align = TL_JUSTIFY, .first = 20, .line_factor = 1.1 };
        tl_layout(t, &f, 460);
        if (k == 2) {                   /* turned: outlines, not the cache */
            l2d_translate(c, 40, -10);
            l2d_rotate(c, 0.1);
        }
        tl_draw(t, c, 20, 20, 0, -1);
        tl_free(t);
    }
}

static uint32_t checksum(const L2dSurface *s)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < s->width * s->height; i++)
        h = (h ^ s->pixels[i]) * 16777619u;
    return h;
}

static void scenes(void)
{
    static const struct { uint32_t sum; const char *what; } want[] = {
        { 0x35FBB358, "shapes, strokes and gradients" }, { 0x41AF88CE, "a page of text" }, { 0x1B0D7E0A, "the page turned" },
    };
    for (int k = 0; k < 3; k++) {
        uint32_t sum[2];
        for (int threads = 0; threads < 2; threads++) {
            L2dSurface *s = l2d_surface_new(500, 520);
            L2dCanvas *c = l2d_canvas_new(s);
            l2d_surface_fill(s, 0xFFFFFFFF);
            l2d_set_threads(threads ? 4 : 1);
            scene(c, k);
            sum[threads] = checksum(s);
            if (write_to && !threads) {
                char name[256];
                snprintf(name, sizeof name, "%s%d.ppm", write_to, k + 1);
                FILE *f = fopen(name, "wb");
                if (f) {
                    fprintf(f, "P6 500 520 255\n");
                    for (int i = 0; i < 500 * 520; i++)
                        for (int j = 16; j >= 0; j -= 8)
                            fputc(s->pixels[i] >> j & 255, f);
                    fclose(f);
                }
            }
            l2d_canvas_free(c);
            l2d_surface_free(s);
        }
        char what[160];
        snprintf(what, sizeof what, "%s (0x%08X)%s", want[k].what, (unsigned)sum[0],
                 sum[0] == sum[1] ? "" : ", not the same with four threads");
        check(sum[0] == want[k].sum && sum[0] == sum[1], what);
    }
    l2d_set_threads(0);
}

static void places(void)
{
    TlText *t = page();
    TlFormat f = { .align = TL_CENTER };
    size_t n;
    const char *s = tl_string(t, &n);
    int bad = 0;
    tl_layout(t, &f, 300);
    for (size_t i = 0; i <= n; i++) {
        double x, y, h;
        if (i < n && (s[i] & 0xC0) == 0x80)
            continue;
        tl_caret(t, i, &x, &y, &h);
        bad += tl_hit(t, x + 0.01, y + h / 2) != i;
    }
    double x, y, h;
    tl_caret(t, (size_t)(strstr(s, "hivatkoz") - s) + 2, &x, &y, &h);
    const char *link = tl_link_at(t, x + 1, y + 1);
    check(!bad && link && !strcmp(link, "https://example.org/"), "every place is found again, and the link");
    tl_free(t);
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "-w")) {
        write_to = argv[2];
        argc -= 2;
        argv += 2;
    }
    if (argc > 2) {
        fonts = tl_fonts_new();
        tl_fonts_add(fonts, argv[1]);
        tl_hyphen_dir(argv[2]);
    } else {
        fonts = tl_fonts_new();     /* the system's only: a pack's fonts would change the pages */
        tl_fonts_add(fonts, "/usr/share/font");
    }
    check(tl_fonts_count(fonts) >= 7, "the system's fonts");
    areas();
    breaks_are("Hello, world (and more) at 3.14% -- $5.00 well-known end\nnext",
               "Hello, |world |(and |more) |at |3.14% |-- |$5.00 |well-|known |end~!next");
    breaks_are("c—d e…f 日本、テ。(x) -foo 12-34 a\u00a0b", "c|—|d |e…|f |日|本、|テ。|(x) |-foo |12-34 |a\u00a0b");
    hyphens_are("en", "hyphenation", "hy-phen-ation");
    hyphens_are("en", "associate", "as-so-ciate");
    hyphens_are("hu", "Árvíztűrő", "Ár-víz-tű-rő");
    hyphens_are("de", "Donaudampfschifffahrt", "Do-nau-dampf-schiff-fahrt");
    hyphens_are("xx", "word", NULL);
    layout();
    places();
    scenes();
    tl_fonts_free(fonts);
    if (failures)
        printf("lept2dtest: %d FAILED\n", failures);
    else
        printf("lept2dtest: all passed\n");
    return failures != 0;
}
