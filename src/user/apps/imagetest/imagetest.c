/*
 * imagetest - boot checks of libimage.so (lib/image.h):
 *
 *   PNM   testimg.ppm (libjpeg's reference image): its size, and its first
 *         pixel against the file's own bytes
 *   JPEG  testorig.jpg, decoded by stb_image, against testimg.ppm (IJG's
 *         decode of it): close (stb_image's IDCT is not IJG's, so not bit
 *         for bit)
 *   PNG   pngtest.png (libpng's test image): its size
 *   WebP  webptest's lossless.webp (the same pixels webptest drew) and
 *         lossy.webp, through image_load
 *   GIF, BMP, TGA  tiny images built here in memory
 *   info  the size and format without decoding
 *   errors not an image, a damaged PNG, a missing file, a 20000x20000 BMP
 *         header (refused before its pixels are allocated)
 *
 * The files are in /apps/tests/share/imgtest (imgtest's) and /tmp/webptest
 * (webptest runs first). Prints PASS/FAIL lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"

#define SHARE "/apps/tests/share/imgtest"

static int failures;

static void check(int ok, const char *what)
{
    printf("imagetest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static unsigned char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc(n > 0 ? n : 1);
    *len = buf ? fread(buf, 1, n, f) : 0;
    fclose(f);
    return buf;
}

static void test_files(void)
{
    char what[200];
    int err;

    /* PNM, then JPEG against it. */
    struct image *ppm = image_load(SHARE "/testimg.ppm", &err);
    size_t plen = 0;
    unsigned char *raw = slurp(SHARE "/testimg.ppm", &plen);
    /* The pixels are the last w*h*3 bytes of the file (after its header). */
    int first_ok = ppm && raw && plen >= (size_t)ppm->width * ppm->height * 3 &&
                   !memcmp(ppm->pixels, raw + plen - (size_t)ppm->width * ppm->height * 3, 3) &&
                   ppm->pixels[3] == 255;
    snprintf(what, sizeof what, "PNM: testimg.ppm %dx%d, %s, first pixel %s", ppm ? ppm->width : 0,
             ppm ? ppm->height : 0, ppm ? ppm->format : image_strerror(err), first_ok ? "right" : "wrong");
    check(ppm && !strcmp(ppm->format, "PNM") && ppm->width == 227 && ppm->height == 149 && first_ok, what);
    free(raw);

    struct image *jpg = image_load(SHARE "/testorig.jpg", &err);
    double diff = 1e9;
    if (jpg && ppm && jpg->width == ppm->width && jpg->height == ppm->height) {
        long sum = 0;
        for (int i = 0; i < jpg->width * jpg->height; i++)
            for (int c = 0; c < 3; c++)
                sum += abs(jpg->pixels[i * 4 + c] - ppm->pixels[i * 4 + c]);
        diff = (double)sum / (jpg->width * jpg->height * 3);
    }
    snprintf(what, sizeof what, "JPEG: testorig.jpg %dx%d, %s, mean difference from IJG's decode %.2f",
             jpg ? jpg->width : 0, jpg ? jpg->height : 0, jpg ? jpg->format : image_strerror(err), diff);
    check(jpg && !strcmp(jpg->format, "JPEG") && diff < 2.0, what);
    image_free(jpg);
    image_free(ppm);

    struct image *png = image_load(SHARE "/pngtest.png", &err);
    snprintf(what, sizeof what, "PNG: pngtest.png %dx%d, %s", png ? png->width : 0, png ? png->height : 0,
             png ? png->format : image_strerror(err));
    check(png && !strcmp(png->format, "PNG") && png->width == 91 && png->height == 69, what);
    image_free(png);

    /* WebP: webptest's 160x120 image, a red disc at (80, 60), the top-left
       corner transparent. */
    struct image *ll = image_load("/tmp/webptest/lossless.webp", &err);
    int ok = ll && ll->width == 160 && ll->height == 120;
    const uint8_t *disc = ok ? ll->pixels + (60 * 160 + 80) * 4 : NULL;
    ok = ok && disc[0] == 220 && disc[1] == 40 && disc[2] == 40 && disc[3] == 255 && ll->pixels[3] == 0;
    snprintf(what, sizeof what, "WebP lossless: %dx%d, %s, the disc and the transparent corner %s",
             ll ? ll->width : 0, ll ? ll->height : 0, ll ? ll->format : image_strerror(err), ok ? "right" : "wrong");
    check(ok && !strcmp(ll->format, "WebP"), what);
    image_free(ll);

    struct image *ly = image_load("/tmp/webptest/lossy.webp", &err);
    ok = ly && ly->width == 160 && ly->height == 120;
    disc = ok ? ly->pixels + (60 * 160 + 80) * 4 : NULL;
    ok = ok && abs(disc[0] - 220) < 16 && abs(disc[1] - 40) < 16 && ly->pixels[3] < 16;
    snprintf(what, sizeof what, "WebP lossy: %dx%d, %s, the disc and the corner %s", ly ? ly->width : 0,
             ly ? ly->height : 0, ly ? ly->format : image_strerror(err), ok ? "close" : "wrong");
    check(ok, what);
    image_free(ly);
}

static void put16(unsigned char *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
static void put32(unsigned char *p, unsigned v) { put16(p, v); put16(p + 2, v >> 16); }

/* A 24-bit BMP, w x h, every pixel (r, g, b) (rows padded to 4 bytes). */
static size_t make_bmp(unsigned char *buf, int w, int h, int r, int g, int b, int pixels)
{
    int row = (w * 3 + 3) & ~3;
    memset(buf, 0, 54);
    buf[0] = 'B'; buf[1] = 'M';
    put32(buf + 2, 54 + row * h);
    put32(buf + 10, 54);
    put32(buf + 14, 40);
    put32(buf + 18, w);
    put32(buf + 22, h);
    put16(buf + 26, 1);
    put16(buf + 28, 24);
    put32(buf + 34, row * h);
    if (!pixels) return 54;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < row; x++)
            buf[54 + y * row + x] = x < w * 3 ? (x % 3 == 0 ? b : x % 3 == 1 ? g : r) : 0;
    return 54 + row * h;
}

static void test_memory(void)
{
    char what[200];
    int err, w, h;
    const char *fmt;

    /* GIF: 1x1, colour 0 red (the classic smallest GIF, recoloured). */
    static const unsigned char gif[] = {
        'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 0xFF, 0, 0, 0, 0, 0,
        0x2C, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0, 0x3B };
    struct image *im = image_load_memory(gif, sizeof gif, &err);
    snprintf(what, sizeof what, "GIF: 1x1 from memory, %s, pixel %02x%02x%02x%02x", im ? im->format : image_strerror(err),
             im ? im->pixels[0] : 0, im ? im->pixels[1] : 0, im ? im->pixels[2] : 0, im ? im->pixels[3] : 0);
    check(im && !strcmp(im->format, "GIF") && im->width == 1 && !memcmp(im->pixels, "\xFF\x00\x00\xFF", 4), what);
    image_free(im);

    /* BMP: 3x2 teal (3 pixels a row, so the rows are padded). */
    unsigned char bmp[54 + 12 * 2];
    size_t blen = make_bmp(bmp, 3, 2, 0, 128, 128, 1);
    im = image_load_memory(bmp, blen, &err);
    int ok = im && im->width == 3 && im->height == 2;
    for (int i = 0; ok && i < 6; i++)
        ok = !memcmp(im->pixels + i * 4, "\x00\x80\x80\xFF", 4);
    snprintf(what, sizeof what, "BMP: 3x2 24-bit from memory, %s, pixels %s", im ? im->format : image_strerror(err),
             ok ? "right" : "wrong");
    check(ok && !strcmp(im->format, "BMP"), what);
    image_free(im);

    /* TGA: 2x2 uncompressed 32-bit, top-left origin, BGRA. */
    unsigned char tga[18 + 16] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 32, 0x28 };
    for (int i = 0; i < 4; i++)
        memcpy(tga + 18 + i * 4, i == 0 ? "\x00\x00\xFF\xFF" : "\xFF\x00\x00\x80", 4);
    im = image_load_memory(tga, sizeof tga, &err);
    ok = im && im->width == 2 && im->height == 2 && !memcmp(im->pixels, "\xFF\x00\x00\xFF", 4) &&
         !memcmp(im->pixels + 12, "\x00\x00\xFF\x80", 4);
    snprintf(what, sizeof what, "TGA: 2x2 32-bit from memory, %s, pixels %s", im ? im->format : image_strerror(err),
             ok ? "right" : "wrong");
    check(ok && !strcmp(im->format, "TGA"), what);
    image_free(im);

    /* Info without decoding: a header alone is enough. */
    unsigned char big[54];
    make_bmp(big, 20000, 20000, 0, 0, 0, 0);
    err = image_info_memory(big, sizeof big, &w, &h, &fmt);
    snprintf(what, sizeof what, "info: a bare BMP header says %dx%d %s", err ? 0 : w, err ? 0 : h, err ? image_strerror(err) : fmt);
    check(!err && w == 20000 && h == 20000 && !strcmp(fmt, "BMP"), what);

    /* Errors. */
    im = image_load_memory(big, sizeof big, &err);
    snprintf(what, sizeof what, "errors: 20000x20000 refused: %s", image_strerror(err));
    check(!im && err == IMAGE_ETOOBIG, what);

    im = image_load_memory("hello, world", 12, &err);
    snprintf(what, sizeof what, "errors: not an image: %s", image_strerror(err));
    check(!im && err == IMAGE_EFORMAT, what);

    size_t plen = 0;
    unsigned char *png = slurp(SHARE "/pngtest.png", &plen);
    im = png ? image_load_memory(png, plen / 3, &err) : NULL;     /* a third of it */
    snprintf(what, sizeof what, "errors: a cut-off PNG: %s", image_strerror(err));
    check(png && !im && err == IMAGE_EDAMAGED, what);
    free(png);

    im = image_load("/no/such/image.png", &err);
    snprintf(what, sizeof what, "errors: a missing file: %s", image_strerror(err));
    check(!im && err == IMAGE_EOPEN, what);
}

int main(void)
{
    printf("imagetest: %s\n", image_version());
    test_files();
    test_memory();
    if (!failures) printf("imagetest: all checks passed\n");
    return failures ? 1 : 0;
}
