/*
 * ttf - TrueType rasterization for POSIX apps, on top of stb_truetype.
 *
 * Only POSIX apps link this (it uses malloc and libm); see lib/ttf.h.
 */

#include "ttf.h"
#include "fs.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

/* Point stb_truetype at newlib. */
#define STBTT_ifloor(x)   ((int)floor(x))
#define STBTT_iceil(x)    ((int)ceil(x))
#define STBTT_sqrt(x)     sqrt(x)
#define STBTT_pow(x, y)   pow(x, y)
#define STBTT_fmod(x, y)  fmod(x, y)
#define STBTT_cos(x)      cos(x)
#define STBTT_acos(x)     acos(x)
#define STBTT_fabs(x)     fabs(x)
#define STBTT_malloc(n, u) ((void)(u), malloc(n))
#define STBTT_free(p, u)   ((void)(u), free(p))
#define STBTT_assert(x)    ((void)0)
#define STBTT_strlen(x)    strlen(x)
#define STBTT_memcpy       memcpy
#define STBTT_memset       memset
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Read a whole file into a freshly malloc'd buffer. Caller frees. */
static unsigned char *read_file(const char *path, uint64_t *size_out)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return NULL;
    unsigned char *buf = malloc(st.size ? st.size : 1);
    if (!buf) { fs_close((uint32_t)h); return NULL; }
    uint64_t got = 0;
    while (got < st.size) {
        int64_t m = fs_read((uint32_t)h, got, buf + got, st.size - got);
        if (m <= 0)
            break;
        got += (uint64_t)m;
    }
    fs_close((uint32_t)h);
    if (got != st.size) { free(buf); return NULL; }
    *size_out = st.size;
    return buf;
}

int ttf_load(const char *path, int px, int mono_w, struct gfx_font *f)
{
    uint64_t size;
    unsigned char *buf = read_file(path, &size);
    if (!buf)
        return -1;

    stbtt_fontinfo font;
    if (!stbtt_InitFont(&font, buf, stbtt_GetFontOffsetForIndex(buf, 0))) {
        free(buf);
        return -1;
    }

    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);

    f->mode = GFX_FONT_GRAY;
    f->first = 32;
    f->count = GFX_GLYPHS;
    f->ascent = (int)(asc * scale + 0.5f);
    f->height = (int)((asc - desc + gap) * scale + 0.5f);

    uint32_t off = 0;
    for (int i = 0; i < GFX_GLYPHS; i++) {      /* rat/charset.h's characters */
        int cp = (int)charset_codepoint(i);
        struct gfx_glyph *g = &f->glyph[i];
        int gw = 0, gh = 0, xo = 0, yo = 0;
        unsigned char *bm = stbtt_GetCodepointBitmap(&font, 0, scale, cp, &gw, &gh, &xo, &yo);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
        int advance = (int)(adv * scale + 0.5f);

        if (gw < 0) gw = 0;
        if (gh < 0) gh = 0;
        if (gw > 255) gw = 255;
        if (gh > 255) gh = 255;
        /* Keep offsets inside the pool. */
        if (off + (uint32_t)gw * gh > GFX_COV_MAX)
            gw = gh = 0;

        g->off = off;
        g->w = (uint8_t)gw;
        g->h = (uint8_t)gh;
        g->yoff = (int8_t)clampi(yo, -128, 127);
        if (mono_w > 0) {
            g->advance = (uint8_t)clampi(mono_w, 0, 255);
            g->xoff = (int8_t)clampi((mono_w - gw) / 2, -128, 127);
        } else {
            g->advance = (uint8_t)clampi(advance, 0, 255);
            g->xoff = (int8_t)clampi(xo, -128, 127);
        }
        for (int i = 0; i < gw * gh; i++)
            f->cov[off + i] = bm ? bm[i] : 0;
        off += (uint32_t)gw * gh;
        if (bm)
            stbtt_FreeBitmap(bm, NULL);
    }

    free(buf);
    return 0;
}

int ttf_bake(const char *path, int px, int mono_w, const char *outpath)
{
    struct gfx_font *f = malloc(sizeof *f);
    if (!f)
        return -1;
    if (ttf_load(path, px, mono_w, f) != 0) {
        free(f);
        return -1;
    }

    /* An RFN2 file holds 16-bit offsets: a glyph past 64 KiB of coverage
       (only at sizes far above a UI font's) is left out, drawn as nothing. */
    uint32_t cov_bytes = 0;
    for (int i = 0; i < f->count; i++) {
        uint32_t end = f->glyph[i].off + (uint32_t)f->glyph[i].w * f->glyph[i].h;
        if (end > 0xFFFF) {
            f->glyph[i].off = 0;
            f->glyph[i].w = f->glyph[i].h = 0;
            continue;
        }
        if (end > cov_bytes)
            cov_bytes = end;
    }

    struct rfn2_header hdr = {
        .magic = { RFN_MAGIC0, RFN_MAGIC1, RFN_MAGIC2, RFN2_MAGIC3 },
        .first = (uint16_t)f->first, .count = (uint16_t)f->count,
        .ascent = (uint16_t)f->ascent, .line_height = (uint16_t)f->height,
        .cov_bytes = cov_bytes,
    };

    int64_t o = fs_open(outpath, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (o < 0) { free(f); return -1; }
    fs_truncate((uint32_t)o);

    uint64_t pos = 0;
    fs_write((uint32_t)o, pos, &hdr, sizeof hdr); pos += sizeof hdr;
    for (int i = 0; i < f->count; i++) {
        struct rfn2_glyph r = {
            (uint16_t)f->glyph[i].off, f->glyph[i].w, f->glyph[i].h,
            f->glyph[i].xoff, f->glyph[i].yoff, f->glyph[i].advance, 0,
        };
        fs_write((uint32_t)o, pos, &r, sizeof r); pos += sizeof r;
    }
    uint64_t c = 0;
    while (c < cov_bytes) {
        uint64_t n = cov_bytes - c;
        if (n > 4096) n = 4096;
        fs_write((uint32_t)o, pos, f->cov + c, n);
        pos += n; c += n;
    }
    fs_close((uint32_t)o);
    free(f);
    return 0;
}
