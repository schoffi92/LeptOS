/*
 * mkttf: bake a TrueType face into an RFN2 grayscale font on the build host.
 *
 *      mkttf <in.ttf> <px> <mono_w> <out.rfn2>
 *
 * mono_w > 0 forces a fixed advance (a monospace cell) and centres each glyph
 * in it; mono_w = 0 keeps the face's proportional advances. This mirrors
 * lib/ttf.c's ttf_load/ttf_bake, but runs on the host so the image can ship a
 * ready grayscale font without the OS having to rasterise one at run time.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include <rat/rfn.h>

#define GLYPHS   CHARSET_COUNT      /* rat/charset.h's characters, matches GFX_GLYPHS */
#define COV_MAX  (64 * 1024)        /* matches GFX_COV_MAX */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static unsigned char *read_file(const char *path, long *size)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    *size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    unsigned char *buf = malloc(*size);
    if (buf && fread(buf, 1, *size, fp) != (size_t)*size) { free(buf); buf = NULL; }
    fclose(fp);
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: %s <in.ttf> <px> <mono_w> <out.rfn2>\n", argv[0]);
        return 2;
    }
    const char *inpath = argv[1];
    int px = atoi(argv[2]);
    int mono_w = atoi(argv[3]);
    const char *outpath = argv[4];

    long fsize;
    unsigned char *buf = read_file(inpath, &fsize);
    if (!buf) { fprintf(stderr, "mkttf: cannot read %s\n", inpath); return 1; }

    stbtt_fontinfo font;
    if (!stbtt_InitFont(&font, buf, stbtt_GetFontOffsetForIndex(buf, 0))) {
        fprintf(stderr, "mkttf: not a TrueType font: %s\n", inpath);
        return 1;
    }

    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);

    static uint8_t cov[COV_MAX];
    struct rfn2_glyph glyph[GLYPHS];
    uint32_t off = 0;

    for (int i = 0; i < GLYPHS; i++) {
        int cp = (int)charset_codepoint(i);
        struct rfn2_glyph *g = &glyph[i];
        int gw = 0, gh = 0, xo = 0, yo = 0;
        unsigned char *bm = stbtt_GetCodepointBitmap(&font, 0, scale, cp, &gw, &gh, &xo, &yo);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&font, cp, &adv, &lsb);
        int advance = (int)(adv * scale + 0.5f);

        if (gw < 0) gw = 0;
        if (gh < 0) gh = 0;
        if (gw > 255) gw = 255;
        if (gh > 255) gh = 255;
        if (off + (uint32_t)gw * gh > COV_MAX || off + (uint32_t)gw * gh > 0xFFFF)
            gw = gh = 0;

        g->off = (uint16_t)off;
        g->w = (uint8_t)gw;
        g->h = (uint8_t)gh;
        g->yoff = (int8_t)clampi(yo, -128, 127);
        g->pad = 0;
        if (mono_w > 0) {
            g->advance = (uint8_t)clampi(mono_w, 0, 255);
            g->xoff = (int8_t)clampi((mono_w - gw) / 2, -128, 127);
        } else {
            g->advance = (uint8_t)clampi(advance, 0, 255);
            g->xoff = (int8_t)clampi(xo, -128, 127);
        }
        for (int i = 0; i < gw * gh; i++)
            cov[off + i] = bm ? bm[i] : 0;
        off += (uint32_t)gw * gh;
        if (bm)
            stbtt_FreeBitmap(bm, NULL);
    }

    uint32_t cov_bytes = off;
    struct rfn2_header hdr = {
        .magic = { RFN_MAGIC0, RFN_MAGIC1, RFN_MAGIC2, RFN2_MAGIC3 },
        .first = 32, .count = GLYPHS,
        .ascent = (uint16_t)(int)(asc * scale + 0.5f),
        .line_height = (uint16_t)(int)((asc - desc + gap) * scale + 0.5f),
        .cov_bytes = cov_bytes,
    };

    FILE *o = fopen(outpath, "wb");
    if (!o) { fprintf(stderr, "mkttf: cannot write %s\n", outpath); return 1; }
    fwrite(&hdr, sizeof hdr, 1, o);
    fwrite(glyph, sizeof glyph[0], GLYPHS, o);
    fwrite(cov, 1, cov_bytes, o);
    fclose(o);

    free(buf);
    return 0;
}
