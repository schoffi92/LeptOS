/*
 * image.c - load images (image.h): /lib/libimage.so.
 *
 * WebP ("RIFF....WEBP") goes to libwebp; everything else to stb_image
 * (third_party/stb), compiled here once with its functions static, so the
 * library exports only image_* and a program with its own stb_image does
 * not clash with ours. Files are read whole and decoded from memory.
 *
 * PNG is also written (image_save_png): our own small encoder, with zlib
 * doing the compression.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"
#include "zlib.h"

/* stb_image: memory only (we read files ourselves), no thread-local error
   string (ld.so has no TLS), no HDR or float paths. Its SSE2 JPEG code is
   built: every x86-64 has SSE2. */
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_ONLY_PNM
#define STBI_MAX_DIMENSIONS (1 << 16)
/* stb_image declares its *_thread functions, never defined with
   STBI_NO_THREAD_LOCALS: GCC says so at the end of the file, so this one is
   off for the whole file (the unused static functions likewise). */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "stb_image.h"
#pragma GCC diagnostic pop

#include <webp/decode.h>
#include <webp/demux.h>

static void set_err(int *err, int e) { if (err) *err = e; }

static int is_webp(const unsigned char *p, size_t len)
{
    return len >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4);
}

/* The format's name from its first bytes, for stb_image's kinds. */
static const char *stb_format(const unsigned char *p, size_t len)
{
    if (len >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return "PNG";
    if (len >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return "JPEG";
    if (len >= 6 && (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6))) return "GIF";
    if (len >= 2 && p[0] == 'B' && p[1] == 'M') return "BMP";
    if (len >= 2 && p[0] == 'P' && (p[1] == '5' || p[1] == '6')) return "PNM";
    return "TGA";                       /* TGA has no signature: stb_image tries it last */
}

int image_info_memory(const void *data, size_t len, int *width, int *height, const char **format)
{
    const unsigned char *p = data;
    int w = 0, h = 0, comp;
    const char *f;
    if (is_webp(p, len)) {
        WebPBitstreamFeatures ft;       /* (an animation: its canvas) */
        if (WebPGetFeatures(p, len, &ft) != VP8_STATUS_OK)
            return IMAGE_EDAMAGED;
        w = ft.width;
        h = ft.height;
        f = "WebP";
    } else {
        if (len > 0x7FFFFFFF || !stbi_info_from_memory(p, (int)len, &w, &h, &comp))
            return IMAGE_EFORMAT;
        f = stb_format(p, len);
    }
    if (width) *width = w;
    if (height) *height = h;
    if (format) *format = f;
    return 0;
}

struct image *image_load_memory(const void *data, size_t len, int *err)
{
    int w, h;
    const char *format;
    int e = image_info_memory(data, len, &w, &h, &format);
    if (e < 0) {
        set_err(err, e);
        return NULL;
    }
    if (w <= 0 || h <= 0 || (uint64_t)w * (uint64_t)h > IMAGE_MAX_PIXELS) {
        set_err(err, w <= 0 || h <= 0 ? IMAGE_EDAMAGED : IMAGE_ETOOBIG);
        return NULL;
    }
    struct image *img = malloc(sizeof *img);
    if (!img) {
        set_err(err, IMAGE_ENOMEM);
        return NULL;
    }
    uint8_t *px;
    if (!strcmp(format, "WebP")) {
        /* Into our own buffer, not libwebp's (its allocator), so image_free
           can always use free(). An animation: its first frame, as the
           animation decoder composes it on the canvas. */
        size_t size = (size_t)w * (size_t)h * 4;
        WebPBitstreamFeatures ft;
        int ok = 0;
        px = malloc(size);
        if (px && WebPGetFeatures(data, len, &ft) == VP8_STATUS_OK) {
            if (!ft.has_animation) {
                ok = WebPDecodeRGBAInto(data, len, px, size, w * 4) != NULL;
            } else {
                WebPData wd = { data, len };
                WebPAnimDecoderOptions opt;
                WebPAnimDecoder *dec = NULL;
                uint8_t *frame;
                int ts;
                if (WebPAnimDecoderOptionsInit(&opt)) {
                    opt.color_mode = MODE_RGBA;
                    dec = WebPAnimDecoderNew(&wd, &opt);
                }
                if (dec && WebPAnimDecoderGetNext(dec, &frame, &ts)) {
                    memcpy(px, frame, size);
                    ok = 1;
                }
                WebPAnimDecoderDelete(dec);
            }
        }
        if (px && !ok) {
            free(px);
            free(img);
            set_err(err, IMAGE_EDAMAGED);
            return NULL;
        }
    } else {
        int comp;
        px = stbi_load_from_memory(data, (int)len, &w, &h, &comp, 4);
        if (!px) {
            free(img);
            set_err(err, IMAGE_EDAMAGED);
            return NULL;
        }
    }
    if (!px) {
        free(img);
        set_err(err, IMAGE_ENOMEM);
        return NULL;
    }
    img->width = w;
    img->height = h;
    img->pixels = px;
    img->format = format;
    set_err(err, 0);
    return img;
}

struct image *image_load(const char *path, int *err)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_err(err, IMAGE_EOPEN);
        return NULL;
    }
    size_t cap = 1 << 16, len = 0, got;
    unsigned char *buf = malloc(cap);
    while (buf && (got = fread(buf + len, 1, cap - len, f)) > 0) {
        len += got;
        if (len == cap) {
            unsigned char *more = realloc(buf, cap *= 2);
            if (!more) { free(buf); buf = NULL; }
            buf = more;
        }
    }
    fclose(f);
    if (!buf) {
        set_err(err, IMAGE_ENOMEM);
        return NULL;
    }
    struct image *img = image_load_memory(buf, len, err);
    free(buf);
    return img;
}

/* stb_image's pixels come from its STBI_MALLOC, which is malloc: one free()
   serves both kinds. */
void image_free(struct image *img)
{
    if (!img) return;
    free(img->pixels);
    free(img);
}

const char *image_strerror(int err)
{
    switch (err) {
    case 0:              return "no error";
    case IMAGE_EOPEN:    return "cannot open the file";
    case IMAGE_EFORMAT:  return "not a PNG, JPEG, GIF, BMP, TGA, PNM or WebP image";
    case IMAGE_EDAMAGED: return "damaged image";
    case IMAGE_ETOOBIG:  return "image too large";
    case IMAGE_ENOMEM:   return "out of memory";
    case IMAGE_EWRITE:   return "cannot write the file";
    case IMAGE_EINVAL:   return "no image to write";
    default:             return "unknown error";
    }
}

const char *image_version(void)
{
    static char v[64];
    if (!v[0]) {
        int d = WebPGetDecoderVersion();
        snprintf(v, sizeof v, "image 1.1 (stb_image 2.34, libwebp %d.%d.%d, zlib %s)",
                 d >> 16, (d >> 8) & 255, d & 255, zlibVersion());
    }
    return v;
}

/* ---- Writing PNG -------------------------------------------------------- */

/* A PNG file is the 8-byte signature and then chunks: length, type, data,
   and a CRC-32 of type and data. IHDR gives the size and pixel format,
   IDAT chunks the zlib-compressed rows (each with a filter byte in front),
   IEND ends it. */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static int put_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t head[8], tail[4];
    put32(head, len);
    memcpy(head + 4, type, 4);
    uLong crc = crc32(0, (const Bytef *)type, 4);
    if (len)
        crc = crc32(crc, data, len);
    put32(tail, (uint32_t)crc);
    return fwrite(head, 1, 8, f) == 8 && (len == 0 || fwrite(data, 1, len, f) == len) &&
           fwrite(tail, 1, 4, f) == 4 ? 0 : -1;
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/* Filter row `cur` (the one above: `prev`, zeros for the first) every
   way PNG knows into cand[0..4], each a filter byte and the row, and pick
   the one whose bytes, as signed numbers, add up smallest: the usual
   guess at what compresses best. */
static const uint8_t *filter_row(const uint8_t *cur, const uint8_t *prev, size_t n, int bpp,
                                 uint8_t *cand[5])
{
    for (int t = 0; t < 5; t++)
        cand[t][0] = (uint8_t)t;
    for (size_t i = 0; i < n; i++) {
        int x = cur[i], a = i >= (size_t)bpp ? cur[i - bpp] : 0, b = prev[i];
        int c = i >= (size_t)bpp ? prev[i - bpp] : 0;
        cand[0][i + 1] = (uint8_t)x;
        cand[1][i + 1] = (uint8_t)(x - a);
        cand[2][i + 1] = (uint8_t)(x - b);
        cand[3][i + 1] = (uint8_t)(x - ((a + b) >> 1));
        cand[4][i + 1] = (uint8_t)(x - paeth(a, b, c));
    }
    int best = 0;
    unsigned long best_sum = ~0ul;
    for (int t = 0; t < 5; t++) {
        unsigned long sum = 0;
        for (size_t i = 1; i <= n; i++)
            sum += (unsigned long)abs((int8_t)cand[t][i]);
        if (sum < best_sum) {
            best_sum = sum;
            best = t;
        }
    }
    return cand[best];
}

#define IDAT_SIZE 65536

int image_save_png(const char *path, int width, int height, const uint8_t *rgba, size_t stride)
{
    if (width <= 0 || height <= 0 || !rgba)
        return IMAGE_EINVAL;
    if ((uint64_t)width * (uint64_t)height > IMAGE_MAX_PIXELS)
        return IMAGE_ETOOBIG;
    if (stride == 0)
        stride = (size_t)width * 4;

    int alpha = 0;                          /* any pixel not fully opaque? */
    for (int y = 0; y < height && !alpha; y++) {
        const uint8_t *p = rgba + (size_t)y * stride;
        for (int x = 0; x < width; x++)
            if (p[x * 4 + 3] != 255) {
                alpha = 1;
                break;
            }
    }
    int bpp = alpha ? 4 : 3;
    size_t n = (size_t)width * bpp;

    /* prev, cur, five candidates of 1 + n, and the IDAT buffer */
    uint8_t *mem = calloc(1, 2 * n + 5 * (n + 1) + IDAT_SIZE);
    if (!mem)
        return IMAGE_ENOMEM;
    uint8_t *prev = mem, *cur = mem + n, *cand[5], *out;
    for (int t = 0; t < 5; t++)
        cand[t] = mem + 2 * n + (size_t)t * (n + 1);
    out = mem + 2 * n + 5 * (n + 1);

    FILE *f = fopen(path, "wb");
    if (!f) {
        free(mem);
        return IMAGE_EWRITE;
    }
    z_stream zs;
    memset(&zs, 0, sizeof zs);
    int ok = deflateInit(&zs, 6) == Z_OK;
    if (!ok) {
        fclose(f);
        remove(path);
        free(mem);
        return IMAGE_ENOMEM;
    }

    static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    uint8_t ihdr[13];
    put32(ihdr, (uint32_t)width);
    put32(ihdr + 4, (uint32_t)height);
    ihdr[8] = 8;                            /* bits per sample */
    ihdr[9] = alpha ? 6 : 2;                /* RGBA or RGB */
    ihdr[10] = ihdr[11] = ihdr[12] = 0;     /* deflate, adaptive filters, not interlaced */
    ok = fwrite(signature, 1, 8, f) == 8 && put_chunk(f, "IHDR", ihdr, 13) == 0;

    zs.next_out = out;
    zs.avail_out = IDAT_SIZE;
    for (int y = 0; y <= height && ok; y++) {
        int flush = y == height ? Z_FINISH : Z_NO_FLUSH;
        if (y < height) {
            const uint8_t *p = rgba + (size_t)y * stride;
            if (alpha) {
                memcpy(cur, p, n);
            } else {
                for (int x = 0; x < width; x++)
                    memcpy(cur + (size_t)x * 3, p + (size_t)x * 4, 3);
            }
            zs.next_in = (Bytef *)filter_row(cur, prev, n, bpp, cand);
            zs.avail_in = (uInt)(n + 1);
            uint8_t *t = prev; prev = cur; cur = t;
        }
        /* Compress what was given; a full buffer becomes one IDAT chunk. */
        for (;;) {
            int z = deflate(&zs, flush);
            if (z != Z_OK && z != Z_STREAM_END && z != Z_BUF_ERROR) {
                ok = 0;
                break;
            }
            if (zs.avail_out == 0 || (z == Z_STREAM_END && zs.avail_out < IDAT_SIZE)) {
                if (put_chunk(f, "IDAT", out, IDAT_SIZE - zs.avail_out) != 0) {
                    ok = 0;
                    break;
                }
                zs.next_out = out;
                zs.avail_out = IDAT_SIZE;
            }
            if (z == Z_STREAM_END || (flush == Z_NO_FLUSH && zs.avail_in == 0 && zs.avail_out > 0))
                break;
        }
    }
    deflateEnd(&zs);
    ok = ok && put_chunk(f, "IEND", NULL, 0) == 0;
    ok = fclose(f) == 0 && ok;
    free(mem);
    if (!ok) {
        remove(path);
        return IMAGE_EWRITE;
    }
    return 0;
}
