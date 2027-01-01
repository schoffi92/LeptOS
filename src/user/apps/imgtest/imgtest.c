/*
 * imgtest - boot checks of the image decoders NetSurf draws pages with:
 *
 *   libjpeg  IJG's own reference test: testorig.jpg (baseline) and
 *            testprog.jpg (progressive), decoded with the integer DCT,
 *            must give testimg.ppm byte for byte -- what libjpeg's
 *            `make test` compares with `cmp`.
 *   libpng   pngtest.png, libpng's test image, decoded to 8-bit RGBA
 *            (the form NetSurf asks for): its size, and the decoded
 *            pixels against a checksum taken from the same decode on the
 *            build machine.
 *   zlib     its version, and a compress/uncompress round trip.
 *
 * The images come from the libraries' distributions (third_party/libjpeg,
 * third_party/libpng), packed in /apps/tests/share/imgtest. Prints
 * PASS/FAIL lines.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#include <png.h>
#include <zlib.h>

#define DIR "/apps/tests/share/imgtest/"

static int failures;

static void check(int ok, const char *what)
{
    printf("imgtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* The whole of a file, malloc'd; its length in *len. */
static unsigned char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 1 << 16, n = 0;
    unsigned char *buf = malloc(cap);
    size_t got;
    while (buf && (got = fread(buf + n, 1, cap - n, f)) > 0) {
        n += got;
        if (n == cap) {
            unsigned char *more = realloc(buf, cap *= 2);
            if (!more) { free(buf); buf = NULL; }
            buf = more;
        }
    }
    fclose(f);
    *len = n;
    return buf;
}

/* ---- libjpeg ---------------------------------------------------------------- */

struct jerr {
    struct jpeg_error_mgr mgr;
    jmp_buf back;
    char msg[JMSG_LENGTH_MAX];
};

static void jpeg_fail(j_common_ptr cinfo)
{
    struct jerr *e = (struct jerr *)cinfo->err;
    cinfo->err->format_message(cinfo, e->msg);
    longjmp(e->back, 1);
}

/* Decode a JPEG to a PPM (the "P6\n<w> <h>\n255\n" header, then RGB rows),
   as djpeg -dct int -ppm writes it. NULL, and a message, on failure. */
static unsigned char *jpeg_to_ppm(const unsigned char *data, size_t len, size_t *out_len,
                                  char *msg, size_t msgcap)
{
    struct jpeg_decompress_struct cinfo;
    struct jerr err;
    unsigned char *volatile ppm = NULL;
    cinfo.err = jpeg_std_error(&err.mgr);
    err.mgr.error_exit = jpeg_fail;
    if (setjmp(err.back)) {
        snprintf(msg, msgcap, "%s", err.msg);
        jpeg_destroy_decompress(&cinfo);
        free(ppm);
        return NULL;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, (unsigned long)len);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.dct_method = JDCT_ISLOW;          /* -dct int */
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    char head[32];
    int hl = snprintf(head, sizeof head, "P6\n%u %u\n255\n", cinfo.output_width, cinfo.output_height);
    size_t row = (size_t)cinfo.output_width * 3;
    *out_len = (size_t)hl + row * cinfo.output_height;
    ppm = malloc(*out_len);
    if (!ppm) {
        snprintf(msg, msgcap, "out of memory");
        jpeg_destroy_decompress(&cinfo);
        return NULL;
    }
    memcpy(ppm, head, (size_t)hl);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW line = ppm + hl + row * cinfo.output_scanline;
        jpeg_read_scanlines(&cinfo, &line, 1);
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    return ppm;
}

static void test_jpeg(const char *name, const unsigned char *ref, size_t ref_len)
{
    char what[200], msg[JMSG_LENGTH_MAX] = "";
    size_t len = 0, ppm_len = 0;
    unsigned char *data = slurp(name, &len);
    unsigned char *ppm = data ? jpeg_to_ppm(data, len, &ppm_len, msg, sizeof msg) : NULL;
    int same = ppm && ref && ppm_len == ref_len && !memcmp(ppm, ref, ref_len);
    snprintf(what, sizeof what, "libjpeg: %s (%zu bytes) -> %zu bytes of PPM, %s%s", name + strlen(DIR), len,
             ppm_len, same ? "identical to testimg.ppm" : "differs from testimg.ppm", msg[0] ? msg : "");
    check(same, what);
    free(ppm);
    free(data);
}

/* ---- libpng ----------------------------------------------------------------- */

/* FNV-1a over the decoded pixels. */
static uint32_t fnv1a(const unsigned char *p, size_t n)
{
    uint32_t h = 2166136261u;
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}

/* pngtest.png, decoded to RGBA by libpng's simplified API on the build
   machine (the same libpng 1.6.59): its size and pixel checksum. */
#define PNGTEST_W 91
#define PNGTEST_H 69
#define PNGTEST_FNV 0xb839d346u

static void test_png(void)
{
    char what[200];
    size_t len = 0;
    unsigned char *data = slurp(DIR "pngtest.png", &len);
    png_image img;
    memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    int ok = data && png_image_begin_read_from_memory(&img, data, len);
    unsigned char *px = NULL;
    uint32_t sum = 0;
    if (ok) {
        img.format = PNG_FORMAT_RGBA;
        px = malloc(PNG_IMAGE_SIZE(img));
        ok = px && png_image_finish_read(&img, NULL, px, 0, NULL);
        if (ok) sum = fnv1a(px, PNG_IMAGE_SIZE(img));
    }
    snprintf(what, sizeof what, "libpng %s: pngtest.png %ux%u, pixels %08x%s%s", png_get_libpng_ver(NULL),
             img.width, img.height, (unsigned)sum, img.warning_or_error ? ": " : "",
             img.warning_or_error ? img.message : "");
    check(ok && img.width == PNGTEST_W && img.height == PNGTEST_H && sum == PNGTEST_FNV, what);
    png_image_free(&img);
    free(px);
    free(data);
}

/* ---- zlib ------------------------------------------------------------------- */

static void test_zlib(void)
{
    static const char text[] = "LeptOS LeptOS LeptOS LeptOS LeptOS LeptOS LeptOS LeptOS -- compress me";
    unsigned char packed[256], back[256];
    uLongf plen = sizeof packed, blen = sizeof back;
    int ok = compress(packed, &plen, (const Bytef *)text, sizeof text) == Z_OK &&
             uncompress(back, &blen, packed, plen) == Z_OK &&
             blen == sizeof text && !memcmp(back, text, sizeof text);
    char what[160];
    snprintf(what, sizeof what, "zlib %s: %zu bytes -> %lu -> back", zlibVersion(), sizeof text,
             (unsigned long)plen);
    check(ok && plen < sizeof text, what);
}

int main(void)
{
    size_t ref_len = 0;
    unsigned char *ref = slurp(DIR "testimg.ppm", &ref_len);
    check(ref != NULL, "reference image testimg.ppm readable");
    test_jpeg(DIR "testorig.jpg", ref, ref_len);
    test_jpeg(DIR "testprog.jpg", ref, ref_len);
    free(ref);
    test_png();
    test_zlib();
    if (!failures) printf("imgtest: all checks passed\n");
    return failures ? 1 : 0;
}
