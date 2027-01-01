/*
 * webptest - boot checks of WebP: libwebp.so, libsharpyuv.so,
 * libwebpmux.so and libwebpdemux.so, round trip, with no file:
 *
 *   lossless  a 160x120 RGBA test image (gradient, a disc, a transparent
 *             corner) encoded lossless and decoded: the same bytes
 *   lossy     the same at quality 90: its features, and how close it comes
 *             back (PSNR)
 *   animation three frames (the disc moving) with WebPAnimEncoder (mux),
 *             read back with WebPAnimDecoder and WebPDemux (demux): frame
 *             count, timestamps, the canvas
 *   metadata  an XMP chunk set with WebPMux and found with WebPDemux
 *
 * It also writes /tmp/webptest/ (the lossy and lossless images and an
 * index.html showing them) for NetSurf, which draws WebP inside pages.
 * Prints PASS/FAIL lines.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <webp/decode.h>
#include <webp/encode.h>
#include <webp/demux.h>
#include <webp/mux.h>

#define W 160
#define H 120
#define DIR "/tmp/webptest"

static int failures;

static void check(int ok, const char *what)
{
    printf("webptest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* RGBA: a blue-to-green gradient, a red disc centred at (cx, 60), and the
   top-left corner transparent. */
static void draw(uint8_t *px, int cx)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint8_t *p = px + (y * W + x) * 4;
            int in = (x - cx) * (x - cx) + (y - 60) * (y - 60) < 30 * 30;
            p[0] = in ? 220 : (uint8_t)(x * 255 / W / 4);
            p[1] = in ? 40 : (uint8_t)(y * 255 / H);
            p[2] = in ? 40 : (uint8_t)(255 - x * 255 / W);
            p[3] = x < 40 && y < 30 ? 0 : 255;
        }
}

static int save(const char *name, const uint8_t *data, size_t len)
{
    char path[64];
    snprintf(path, sizeof path, DIR "/%s", name);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(data, 1, len, f) == len;
    if (f) fclose(f);
    return ok;
}

static void test_still(const uint8_t *img)
{
    char what[200];
    int dv = WebPGetDecoderVersion(), ev = WebPGetEncoderVersion();

    /* Lossless: bit for bit (transparent pixels keep their colour, as
       exact=0 may not: compare the opaque ones fully, the alpha of all). */
    uint8_t *ll = NULL;
    size_t ll_len = WebPEncodeLosslessRGBA(img, W, H, W * 4, &ll);
    int w = 0, h = 0, same = 0;
    uint8_t *back = ll_len ? WebPDecodeRGBA(ll, ll_len, &w, &h) : NULL;
    if (back && w == W && h == H) {
        same = 1;
        for (int i = 0; i < W * H && same; i++)
            same = back[i * 4 + 3] == img[i * 4 + 3] &&
                   (img[i * 4 + 3] == 0 || !memcmp(back + i * 4, img + i * 4, 3));
    }
    snprintf(what, sizeof what, "lossless: %dx%d RGBA -> %zu bytes -> %dx%d, %s (libwebp %d.%d.%d)", W, H, ll_len,
             w, h, same ? "same pixels" : "different", dv >> 16, (dv >> 8) & 255, dv & 255);
    check(same && ll_len > 0 && ll_len < W * H * 4, what);
    WebPFree(back);

    /* Lossy, quality 90. */
    uint8_t *ly = NULL;
    size_t ly_len = WebPEncodeRGBA(img, W, H, W * 4, 90, &ly);
    WebPBitstreamFeatures ft;
    int fok = ly_len && WebPGetFeatures(ly, ly_len, &ft) == VP8_STATUS_OK;
    back = ly_len ? WebPDecodeRGBA(ly, ly_len, &w, &h) : NULL;
    double se = 0;
    int n = 0;
    for (int i = 0; back && i < W * H; i++)
        if (img[i * 4 + 3])
            for (int c = 0; c < 3; c++, n++) {
                double d = back[i * 4 + c] - img[i * 4 + c];
                se += d * d;
            }
    double psnr = n && se > 0 ? 10 * log10(255.0 * 255.0 / (se / n)) : 99;
    snprintf(what, sizeof what, "lossy q90: %zu bytes, %dx%d, %s, alpha %s, PSNR %.1f dB (encoder %d.%d.%d)",
             ly_len, fok ? ft.width : 0, fok ? ft.height : 0, fok && ft.format == 1 ? "lossy" : "?",
             fok && ft.has_alpha ? "yes" : "no", psnr, ev >> 16, (ev >> 8) & 255, ev & 255);
    check(fok && ft.width == W && ft.height == H && ft.has_alpha && ft.format == 1 && !ft.has_animation &&
          psnr > 28, what);    /* (not smaller than lossless: flat colours suit lossless) */
    WebPFree(back);

    /* For NetSurf: the two images on a page, on a pale yellow background
       that the transparent corner shows. */
    static const char html[] =
        "<!DOCTYPE html><html><head><title>WebP on LeptOS</title></head>\n"
        "<body style=\"background:#ffffcc\"><h1>WebP on LeptOS</h1>\n"
        "<p>Lossy (quality 90) and lossless, written by webptest. The top-left corner is transparent.</p>\n"
        "<p><img src=\"lossy.webp\" width=\"320\" height=\"240\"> "
        "<img src=\"lossless.webp\" width=\"320\" height=\"240\"></p></body></html>\n";
    mkdir(DIR, 0755);
    check(save("lossy.webp", ly, ly_len) && save("lossless.webp", ll, ll_len) &&
          save("index.html", (const uint8_t *)html, sizeof html - 1), "wrote " DIR "/ (lossy.webp, lossless.webp, index.html)");
    WebPFree(ll);
    WebPFree(ly);
}

static void test_animation(void)
{
    char what[200];
    WebPAnimEncoderOptions eo;
    WebPConfig cfg;
    WebPData anim = { NULL, 0 };
    static uint8_t frame[W * H * 4];
    int ok = WebPAnimEncoderOptionsInit(&eo) && WebPConfigInit(&cfg);
    eo.anim_params.loop_count = 0;
    cfg.lossless = 1;
    WebPAnimEncoder *enc = ok ? WebPAnimEncoderNew(W, H, &eo) : NULL;
    for (int i = 0; enc && i < 3; i++) {
        WebPPicture pic;
        WebPPictureInit(&pic);
        pic.width = W;
        pic.height = H;
        pic.use_argb = 1;
        draw(frame, 40 + i * 40);
        ok = ok && WebPPictureImportRGBA(&pic, frame, W * 4) && WebPAnimEncoderAdd(enc, &pic, i * 100, &cfg);
        WebPPictureFree(&pic);
    }
    ok = ok && enc && WebPAnimEncoderAdd(enc, NULL, 300, &cfg) && WebPAnimEncoderAssemble(enc, &anim);
    WebPAnimEncoderDelete(enc);
    if (!ok) {
        check(0, "animation: encode three frames");
        return;
    }

    /* Back, frame by frame: each a full canvas, the disc further right. */
    WebPAnimDecoderOptions dopt;
    WebPAnimDecoderOptionsInit(&dopt);
    dopt.color_mode = MODE_RGBA;
    WebPAnimDecoder *dec = WebPAnimDecoderNew(&anim, &dopt);
    WebPAnimInfo ai;
    int frames = 0, stamps_ok = 1, discs_ok = 1;
    if (dec && WebPAnimDecoderGetInfo(dec, &ai)) {
        while (WebPAnimDecoderHasMoreFrames(dec)) {
            uint8_t *buf;
            int ts;
            if (!WebPAnimDecoderGetNext(dec, &buf, &ts)) break;
            stamps_ok &= ts == (frames + 1) * 100;
            int cx = 40 + frames * 40;
            discs_ok &= buf[(60 * W + cx) * 4] == 220 && buf[(60 * W + cx) * 4 + 1] == 40;
            frames++;
        }
    }
    WebPAnimDecoderDelete(dec);

    WebPDemuxer *dmx = WebPDemux(&anim);
    uint32_t dframes = dmx ? WebPDemuxGetI(dmx, WEBP_FF_FRAME_COUNT) : 0;
    uint32_t flags = dmx ? WebPDemuxGetI(dmx, WEBP_FF_FORMAT_FLAGS) : 0;
    WebPDemuxDelete(dmx);
    snprintf(what, sizeof what, "animation: %zu bytes, %ux%u canvas, %d frames decoded (demux counts %u), "
             "timestamps %s, the disc %s", anim.size, dec ? ai.canvas_width : 0, dec ? ai.canvas_height : 0,
             frames, dframes, stamps_ok ? "100/200/300 ms" : "wrong", discs_ok ? "moves" : "wrong");
    check(frames == 3 && dframes == 3 && (flags & ANIMATION_FLAG) && stamps_ok && discs_ok, what);

    /* Metadata: an XMP chunk set with the muxer, found by the demuxer. */
    static const char xmp[] = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">LeptOS</x:xmpmeta>";
    WebPData meta = { (const uint8_t *)xmp, sizeof xmp - 1 }, out = { NULL, 0 };
    WebPMux *mux = WebPMuxCreate(&anim, 1);
    int mok = mux && WebPMuxSetChunk(mux, "XMP ", &meta, 1) == WEBP_MUX_OK && WebPMuxAssemble(mux, &out) == WEBP_MUX_OK;
    WebPMuxDelete(mux);
    WebPChunkIterator it;
    dmx = mok ? WebPDemux(&out) : NULL;
    int found = dmx && WebPDemuxGetChunk(dmx, "XMP ", 1, &it) && it.chunk.size == meta.size &&
                !memcmp(it.chunk.bytes, xmp, meta.size);
    if (found) WebPDemuxReleaseChunkIterator(&it);
    WebPDemuxDelete(dmx);
    snprintf(what, sizeof what, "metadata: XMP chunk (%zu bytes) added by WebPMux, %s by WebPDemux", meta.size,
             found ? "found" : "not found");
    check(found, what);
    WebPDataClear(&out);
    WebPDataClear(&anim);
}

int main(void)
{
    static uint8_t img[W * H * 4];
    draw(img, 80);
    test_still(img);
    test_animation();
    if (!failures) printf("webptest: all checks passed\n");
    return failures ? 1 : 0;
}
