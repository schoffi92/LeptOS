/*
 * pdfouttest - libpdfout.so: a PDF of two pages is written and taken apart
 * again: every object where the table says, the drawing as operators, the
 * text's characters, a picture's pixels, and the font that went along,
 * whose letters must be the original's.
 *
 *   pdfouttest [FONT [FILE]]           FILE: keep the PDF there
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <zlib.h>

#include "pdfout.h"

static int failures;
static char *file;
static size_t size;

static void check(int ok, const char *what)
{
    printf("pdfouttest: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

/* The first object that has the text in its dictionary; NULL: none. */
static const char *object_with(const char *text)
{
    size_t n = strlen(text);
    for (size_t i = 0; i + n <= size; i++) {
        if (memcmp(file + i, text, n) != 0)
            continue;
        while (i > 0 && memcmp(file + i, " 0 obj", 6) != 0)
            i--;
        return file + i;
    }
    return NULL;
}

static const char *object_number(int k)
{
    char head[32];
    size_t n = (size_t)snprintf(head, sizeof head, "\n%d 0 obj", k);
    for (size_t i = 0; i + n <= size; i++)
        if (!memcmp(file + i, head, n))
            return file + i + 1;
    return NULL;
}

/* The number after a name in an object: "/Length 12". */
static long number(const char *obj, const char *name)
{
    const char *p = obj ? strstr(obj, name) : NULL;
    return p ? strtol(p + strlen(name), NULL, 10) : -1;
}

/* An object's stream, unpacked; free() it. */
static uint8_t *stream(const char *obj, size_t *out)
{
    const char *p = obj ? strstr(obj, "stream\n") : NULL;
    long n = number(obj, "/Length ");
    uLongf cap = 4 * 1024 * 1024;
    uint8_t *b = malloc(cap + 1);
    if (!p || n < 0 || !b || uncompress(b, &cap, (const Bytef *)p + 7, (uLong)n) != Z_OK) {
        free(b);
        return NULL;
    }
    b[cap] = 0;
    *out = cap;
    return b;
}

static double off;                      /* how far two outlines are apart */
static double seen[4096];
static int nseen;

static void keep(void *data, int op, const double *v)
{
    static const int points[] = { 1, 1, 2, 3, 0 };
    int *at = data;
    for (int i = 0; i < points[op] * 2; i++, (*at)++) {
        if (nseen <= *at && *at < 4096)
            seen[nseen++] = v[i];
        else if (*at < 4096)
            off = fmax(off, fabs(seen[*at] - v[i]));
    }
}

static int same_letter(L2dFont *a, L2dFont *b, int glyph)
{
    L2dPath *p = l2d_path_new(), *q = l2d_path_new();
    int n = 0, m = 0, ok = l2d_font_outline(a, glyph, p) == 0 && l2d_font_outline(b, glyph, q) == 0;
    nseen = 0;
    off = 0;
    l2d_path_walk(p, keep, &n);
    l2d_path_walk(q, keep, &m);
    l2d_path_free(p);
    l2d_path_free(q);
    return ok && n > 0 && n == m && off == 0;
}

int main(int argc, char **argv)
{
    const char *path = argc > 2 ? argv[2] : "/tmp/pdfouttest.pdf";
    L2dFont *font = l2d_font_open(argc > 1 ? argv[1] : "/usr/share/font/DejaVuSerif.ttf", 0);
    PdfOut *pdf = pdf_create(path);
    check(font && pdf, "a font, a file");
    if (!font || !pdf)
        return 1;
    PdfInfo info = { .title = "Pr\xC3\xB3" "ba (1)", .creator = "pdfouttest", .lang = "hu" };
    pdf_info(pdf, &info);
    L2dCanvas *c = pdf_page(pdf, 300, 200);
    l2d_text(c, font, 12, 20, 40, "\xC5\xB0r \xE2\x82\xAC", 0xFF000000);        /* Űr € */
    l2d_fill_rect(c, 20, 60, 50, 30, 0x80FF0000);
    l2d_link(c, 20, 60, 50, 30, "https://example.org/a b");
    c = pdf_page(pdf, 300, 200);
    L2dSurface *s = l2d_surface_new(2, 1);
    s->pixels[0] = 0xFF102030;
    s->pixels[1] = 0x80800000;
    l2d_image(c, s, 10, 10, 20, 10);
    l2d_image(c, s, 50, 10, 20, 10);
    pdf_outline(pdf, 0, "One", 1, 0);
    pdf_outline(pdf, 1, "Two", 2, 50);
    check(pdf_page_count(pdf) == 2 && pdf_finish(pdf) == 0, "two pages written");

    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        size = (size_t)ftell(f);
        rewind(f);
        file = calloc(1, size + 1);
        size = file ? fread(file, 1, size, f) : 0;
        fclose(f);
    }
    check(size > 1000 && !memcmp(file, "%PDF-1.7\n", 9) && !memcmp(file + size - 6, "%%EOF\n", 6), "it is a PDF");
    if (size <= 1000)
        return 1;
    /* The table at the end: each object where it says. */
    const char *p = file + size - 9;
    while (p > file && memcmp(p, "startxref", 9) != 0)
        p--;
    long xref = strtol(p + 9, NULL, 10);
    int first, count = 0, wrong = 0;
    if (xref > 0 && xref < (long)size && sscanf(file + xref, "xref\n%d %d", &first, &count) == 2) {
        const char *e = strchr(file + xref + 5, '\n') + 1;
        for (int i = 1; i < count; i++) {
            char head[32];
            int n = snprintf(head, sizeof head, "%d 0 obj", i);
            long at = strtol(e + 20 * i, NULL, 10);
            wrong += at <= 0 || at + n >= (long)size || memcmp(file + at, head, (size_t)n) != 0;
        }
    }
    check(count > 10 && !wrong, "every object is where the table says");
    check(object_with("/Title<FEFF0050007200F3006200610020002800310029>") && object_with("/Lang(hu)"),
          "the title in Hungarian, the language");
    check(object_with("/URI(https://example.org/a%20b)") && object_with("/Rect[20 110 70 140 ]"), "a link and its place");
    check(object_with("/Title(Two)") && object_with("/XYZ null 150 null"), "the contents list");

    size_t n = 0;
    uint8_t *b = stream(object_number((int)number(object_with("/Type/Page/"), "/Contents ")), &n);
    char want[128];
    int u = l2d_font_glyph(font, 0x170), r = l2d_font_glyph(font, 'r'), euro = l2d_font_glyph(font, 0x20AC);
    snprintf(want, sizeof want, "[<%04X", u);
    check(b && strstr((char *)b, "1 0 0 -1 0 200 cm") && strstr((char *)b, "1 0 0 rg") &&
              strstr((char *)b, "20 60 m\n70 60 l\n70 90 l\n20 90 l\nh\nf\n") && strstr((char *)b, "12 0 0 -12 20 40 Tm") &&
              strstr((char *)b, want),
          "a rectangle and text as operators");
    free(b);
    check(object_with("/ca 0.502 ") != NULL, "transparency");

    b = stream(object_with("/ColorSpace/DeviceRGB/BitsPerComponent 8/SMask"), &n);
    static const uint8_t rgb[] = { 0x10, 0x20, 0x30, 0xFF, 0, 0 };
    int ok = b && n == 6 && !memcmp(b, rgb, 6);
    free(b);
    b = stream(object_with("/ColorSpace/DeviceGray"), &n);
    ok = ok && b && n == 2 && b[0] == 0xFF && b[1] == 0x80;
    free(b);
    const char *once = object_with("/ColorSpace/DeviceGray");
    int more = 0;
    for (const char *q = once + 10; q + 24 < file + size; q++)
        more += !memcmp(q, "/ColorSpace/DeviceGray", 22);
    check(ok && more == 1, "a picture and what is clear in it, once in the file");

    b = stream(object_number((int)number(object_with("/Subtype/Type0"), "/ToUnicode ")), &n);
    snprintf(want, sizeof want, "<%04X><20AC>", euro);
    check(b && strstr((char *)b, want), "the characters its letters stand for");
    free(b);

    b = stream(object_with("/Length1 "), &n);
    L2dFont *cut = b ? l2d_font_memory(b, n, 0) : NULL;
    size_t whole;
    l2d_font_data(font, &whole);
    int spare = l2d_font_glyph(font, 'q');
    L2dPath *q = l2d_path_new();
    double box[4];
    ok = cut && n < whole / 4 && same_letter(font, cut, u) && same_letter(font, cut, r) && same_letter(font, cut, euro) &&
         fabs(l2d_font_advance(cut, euro) - l2d_font_advance(font, euro)) < 1e-9;
    ok = ok && (l2d_font_outline(cut, spare, q) != 0 || !l2d_path_bounds(q, box));
    printf("pdfouttest: the font: %u of %u bytes, the PDF: %u\n", (unsigned)n, (unsigned)whole, (unsigned)size);
    check(ok, "the font has the letters used, and no others");
    l2d_path_free(q);
    l2d_font_free(cut);
    free(b);
    free(file);
    l2d_surface_free(s);
    l2d_font_free(font);
    if (argc <= 2)
        unlink(path);
    check(pdf_create("/no/such/folder/a.pdf") == NULL, "a file that cannot be made");
    printf(failures ? "pdfouttest: %d FAILED\n" : "pdfouttest: all passed\n", failures);
    return failures != 0;
}
