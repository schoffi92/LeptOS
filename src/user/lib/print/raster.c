/* raster.c - see print_in.h: pages as pixels, as printers take them: PWG
   raster (PWG 5102.4) and Apple's URF. The same packing in both: each line
   with how often it repeats, in it runs and rows of pixels. */
#include <stdlib.h>
#include <string.h>

#include "print_in.h"

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

int prt_raster_begin(struct raster *r, FILE *f, int urf, const char *media, int dpi, int gray, int sides, int back)
{
    *r = (struct raster){ .f = f, .urf = urf, .dpi = dpi, .gray = gray, .sides = sides, .back = back, .media = media };
    if (print_media_size(media, &r->pw, &r->ph) != 0) return -1;
    r->w = (int)(r->pw * dpi / 72 + 0.01);
    r->h = (int)(r->ph * dpi / 72 + 0.01);
    if (r->w < 1 || r->h < 1 || r->w > 30000 || r->h > 60000) return -1;
    r->line = malloc((size_t)r->w * 6);
    r->out = malloc((size_t)r->w * 4 + 16);
    static const uint8_t none[12];
    if (urf) r->bad = fwrite("UNIRAST", 1, 8, f) != 8 || fwrite(none, 1, 4, f) != 4;
    else r->bad = fwrite("RaS2", 1, 4, f) != 4;
    return r->line && r->out && !r->bad ? 0 : -1;
}

/* The back of a sheet, as the printer wants it: turned over how? */
static void turned(const struct raster *r, int *fx, int *fy)
{
    *fx = *fy = 1;
    if (!r->sides || !(r->pages & 1)) return;
    int tumble = r->sides == PRINT_SHORT_EDGE;
    switch (r->back) {
    case PRINT_FLIPPED: *(tumble ? fx : fy) = -1; break;
    case PRINT_ROTATED: if (!tumble) *fx = *fy = -1; break;
    case PRINT_MANUAL_TUMBLE: if (tumble) *fx = *fy = -1; break;
    }
}

static void head(struct raster *r, int fx, int fy)
{
    uint8_t h[1796] = { 0 };
    int bytes = r->gray ? 1 : 3;
    if (r->urf) {
        h[0] = (uint8_t)(bytes * 8);
        h[1] = r->gray ? 0 : 1;
        h[2] = !r->sides ? 1 : r->sides == PRINT_SHORT_EDGE ? 2 : 3;
        h[3] = 4;                               /* usual quality */
        be32(h + 12, (uint32_t)r->w);
        be32(h + 16, (uint32_t)r->h);
        be32(h + 20, (uint32_t)r->dpi);
        r->bad |= fwrite(h, 1, 32, r->f) != 32;
        return;
    }
    memcpy(h, "PwgRaster", 9);
    be32(h + 272, r->sides != 0);
    be32(h + 276, (uint32_t)r->dpi);
    be32(h + 280, (uint32_t)r->dpi);
    be32(h + 340, 1);
    be32(h + 352, (uint32_t)(r->pw + 0.5));
    be32(h + 356, (uint32_t)(r->ph + 0.5));
    be32(h + 368, r->sides == PRINT_SHORT_EDGE);
    be32(h + 372, (uint32_t)r->w);
    be32(h + 376, (uint32_t)r->h);
    be32(h + 384, 8);
    be32(h + 388, (uint32_t)bytes * 8);
    be32(h + 392, (uint32_t)(r->w * bytes));
    be32(h + 400, r->gray ? 18 : 19);
    be32(h + 420, (uint32_t)bytes);
    be32(h + 456, (uint32_t)fx);
    be32(h + 460, (uint32_t)fy);
    be32(h + 472, (uint32_t)r->w);
    be32(h + 476, (uint32_t)r->h);
    snprintf((char *)h + 1732, 64, "%s", r->media);
    r->bad |= fwrite(h, 1, sizeof h, r->f) != sizeof h;
}

static void one_line(const L2dSurface *s, int y, int fx, int gray, uint8_t *to)
{
    const uint32_t *p = s->pixels + (size_t)y * (size_t)s->stride;
    for (int i = 0; i < s->width; i++) {
        uint32_t c = p[fx > 0 ? i : s->width - 1 - i];
        int R = c >> 16 & 255, G = c >> 8 & 255, B = c & 255;
        if (gray) *to++ = (uint8_t)((R * 54 + G * 183 + B * 19 + 128) >> 8);
        else {
            *to++ = (uint8_t)R;
            *to++ = (uint8_t)G;
            *to++ = (uint8_t)B;
        }
    }
}

static size_t pack(const uint8_t *p, int n, int b, uint8_t *out)
{
    uint8_t *o = out;
    for (int i = 0; i < n; ) {
        int k = 1;
        while (i + k < n && k < 128 && !memcmp(p + (size_t)(i + k) * (size_t)b, p + (size_t)i * (size_t)b, (size_t)b)) k++;
        if (k == 1) {                           /* different ones, up to the next two alike */
            while (i + k < n && k < 128 && (i + k + 1 >= n || memcmp(p + (size_t)(i + k) * (size_t)b, p + (size_t)(i + k + 1) * (size_t)b, (size_t)b))) k++;
            *o++ = (uint8_t)(k == 1 ? 0 : 257 - k);
            memcpy(o, p + (size_t)i * (size_t)b, (size_t)(k * b));
            o += k * b;
        } else {
            *o++ = (uint8_t)(k - 1);
            memcpy(o, p + (size_t)i * (size_t)b, (size_t)b);
            o += b;
        }
        i += k;
    }
    return (size_t)(o - out);
}

int prt_raster_page(struct raster *r, const L2dSurface *s)
{
    int fx, fy, b = r->gray ? 1 : 3;
    size_t n = (size_t)(r->w * b);
    uint8_t *line = r->line, *next = r->line + r->w * 3;
    if (s->width != r->w || s->height != r->h) return -1;
    turned(r, &fx, &fy);
    head(r, fx, fy);
    for (int y = 0; y < r->h && !r->bad; ) {
        int k = 1;
        one_line(s, fy > 0 ? y : r->h - 1 - y, fx, r->gray, line);
        for (; y + k < r->h && k < 256; k++) {
            one_line(s, fy > 0 ? y + k : r->h - 1 - y - k, fx, r->gray, next);
            if (memcmp(line, next, n)) break;
        }
        r->out[0] = (uint8_t)(k - 1);
        size_t m = 1 + pack(line, r->w, b, r->out + 1);
        r->bad |= fwrite(r->out, 1, m, r->f) != m;
        y += k;
    }
    r->pages++;
    return r->bad ? -1 : 0;
}

int prt_raster_end(struct raster *r)
{
    uint8_t n[4];
    if (r->urf && r->f) {
        be32(n, (uint32_t)r->pages);
        r->bad |= fseek(r->f, 8, SEEK_SET) != 0 || fwrite(n, 1, 4, r->f) != 4 || fseek(r->f, 0, SEEK_END) != 0;
    }
    free(r->line);
    free(r->out);
    r->line = r->out = NULL;
    return r->bad ? -1 : 0;
}
