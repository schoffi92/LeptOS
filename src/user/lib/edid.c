/*
 * EDID base block parsing (edid.h). The layout, by byte offset:
 *
 *     0..7    header 00 FF FF FF FF FF FF 00
 *     8..9    manufacturer: three letters of 5 bits each, big-endian ('A' = 1)
 *    10..11   product code, little-endian
 *    18..19   EDID version and revision
 *    35..37   established timings: one bit per old VESA mode
 *    38..53   standard timings: 8 x 2 bytes (width/8 - 31; aspect, Hz - 60)
 *    54..125  4 x 18-byte descriptors: a detailed timing if its pixel clock
 *             is not 0, else a display descriptor (tag at byte 3: 0xFC is
 *             the monitor name). The first is the preferred timing.
 *    127      checksum: all 128 bytes add up to 0
 */

#include "edid.h"

static const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

/* The established timings, bit 7 of byte 35 first. Interlaced and odd
   Macintosh modes are 0x0 and skipped. */
static const struct edid_mode established[17] = {
    {720, 400, 70}, {720, 400, 88}, {640, 480, 60}, {640, 480, 67},
    {640, 480, 72}, {640, 480, 75}, {800, 600, 56}, {800, 600, 60},
    {800, 600, 72}, {800, 600, 75}, {832, 624, 75}, {0, 0, 0},
    {1024, 768, 60}, {1024, 768, 70}, {1024, 768, 75}, {1280, 1024, 75},
    {1152, 870, 75},
};

const char *edid_error(int error)
{
    switch (error) {
    case EDID_OK:           return "ok";
    case EDID_SHORT:        return "too short";
    case EDID_BAD_HEADER:   return "bad header";
    case EDID_BAD_CHECKSUM: return "bad checksum";
    }
    return "?";
}

/* Add a mode unless it is 0x0 or already listed. */
static void add_mode(struct edid_info *e, uint16_t w, uint16_t h, uint16_t hz)
{
    if (w == 0 || h == 0)
        return;
    for (int i = 0; i < e->count; i++)
        if (e->modes[i].width == w && e->modes[i].height == h) {
            if (hz > e->modes[i].refresh && i != 0)
                e->modes[i].refresh = hz;   /* keep the best rate (not the preferred's) */
            return;
        }
    if (e->count < EDID_MAX_MODES)
        e->modes[e->count++] = (struct edid_mode){w, h, hz};
}

/* An 18-byte detailed timing: its active size and refresh rate. */
static struct edid_mode detailed(const uint8_t *d, uint16_t *w_mm, uint16_t *h_mm)
{
    uint32_t clock = (uint32_t)(d[0] | d[1] << 8) * 10000;      /* Hz */
    uint32_t ha = d[2] | (d[4] & 0xF0) << 4, hb = d[3] | (d[4] & 0x0F) << 8;
    uint32_t va = d[5] | (d[7] & 0xF0) << 4, vb = d[6] | (d[7] & 0x0F) << 8;
    uint32_t total = (ha + hb) * (va + vb);
    struct edid_mode m = {(uint16_t)ha, (uint16_t)va, 0};
    if (total)
        m.refresh = (uint16_t)((clock + total / 2) / total);
    if (d[17] & 0x80) {                 /* interlaced: each field is half */
        m.height = (uint16_t)(va * 2);
    }
    if (w_mm) {
        *w_mm = (uint16_t)(d[12] | (d[14] & 0xF0) << 4);
        *h_mm = (uint16_t)(d[13] | (d[14] & 0x0F) << 8);
    }
    return m;
}

int edid_parse(const uint8_t *b, size_t length, struct edid_info *e)
{
    if (length < EDID_BLOCK)
        return EDID_SHORT;
    for (int i = 0; i < 8; i++)
        if (b[i] != header[i])
            return EDID_BAD_HEADER;
    uint8_t sum = 0;
    for (int i = 0; i < EDID_BLOCK; i++)
        sum = (uint8_t)(sum + b[i]);
    if (sum != 0)
        return EDID_BAD_CHECKSUM;

    *e = (struct edid_info){0};
    uint16_t id = (uint16_t)(b[8] << 8 | b[9]);
    e->vendor[0] = (char)('A' - 1 + (id >> 10 & 31));
    e->vendor[1] = (char)('A' - 1 + (id >> 5 & 31));
    e->vendor[2] = (char)('A' - 1 + (id & 31));
    e->product = (uint16_t)(b[10] | b[11] << 8);
    e->version = b[18];
    e->revision = b[19];

    /* The descriptors: the preferred timing first, then the others. */
    for (int i = 0; i < 4; i++) {
        const uint8_t *d = b + 54 + i * 18;
        if (d[0] | d[1]) {
            struct edid_mode m = detailed(d, i == 0 ? &e->width_mm : 0, i == 0 ? &e->height_mm : 0);
            if (i == 0)
                e->preferred = m;
            add_mode(e, m.width, m.height, m.refresh);
        } else if (d[3] == 0xFC) {                      /* the monitor name */
            int n = 0;
            while (n < 13 && d[5 + n] != 0x0A && d[5 + n] != 0)
                n++;
            while (n > 0 && d[5 + n - 1] == ' ')
                n--;
            for (int k = 0; k < n; k++)
                e->name[k] = (char)d[5 + k];
            e->name[n] = 0;
        }
    }

    /* Standard timings. The aspect code 0 is 16:10 from EDID 1.3 on (1:1
       before). 01 01 is an unused slot. */
    for (int i = 0; i < 8; i++) {
        uint8_t x = b[38 + i * 2], y = b[39 + i * 2];
        if ((x == 0x01 && y == 0x01) || x == 0)
            continue;
        uint32_t w = (x + 31u) * 8, h;
        switch (y >> 6) {
        case 0:  h = (e->version > 1 || e->revision >= 3) ? w * 10 / 16 : w; break;
        case 1:  h = w * 3 / 4; break;
        case 2:  h = w * 4 / 5; break;
        default: h = w * 9 / 16; break;
        }
        add_mode(e, (uint16_t)w, (uint16_t)h, (uint16_t)((y & 63) + 60));
    }

    /* Established timings. */
    for (int i = 0; i < 17; i++) {
        uint8_t byte = b[35 + i / 8];
        if (byte & (0x80 >> (i % 8)))
            add_mode(e, established[i].width, established[i].height, established[i].refresh);
    }
    return EDID_OK;
}
