/*
 * xbox.c - Xbox controllers on USB, for xhcid. They are not HID devices:
 * each speaks Microsoft's own protocol on a vendor-specific interface,
 * over an interrupt IN and an interrupt OUT endpoint.
 *
 * Xbox 360 (interface class ff/5d/01, "XInput"). Reports of 20 bytes:
 *
 *   0  type (0x00: input)       1  length (0x14)
 *   2  D-pad up 0x01, down 0x02, left 0x04, right 0x08,
 *      Start 0x10, Back 0x20, left stick 0x40, right stick 0x80
 *   3  LB 0x01, RB 0x02, Guide 0x04, A 0x10, B 0x20, X 0x40, Y 0x80
 *   4  left trigger, 5 right trigger (0..255)
 *   6  left stick X, 8 Y, 10 right stick X, 12 Y (signed 16-bit, Y up)
 *
 * The ring of lights around the Guide button is set with 01 03 <pattern>
 * (6..9: one quadrant lit, "player 1".."4"); rumble is 00 08 00 <big>
 * <small> 00 00 00.
 *
 * Xbox One and Series (class ff/47/d0, "GIP", the Gaming Input
 * Protocol). Every packet starts with a header:
 *
 *   0  command   1  flags (0x20: a system message; 0x10: "acknowledge me")
 *   2  sequence  3  payload length
 *
 * The pad says nothing until it is told to power on (05 20 <seq> 01 00);
 * then its light goes on with 0a 20 <seq> 03 00 01 14, and 06 20 <seq> 02
 * 01 00 tells it that authentication is done (a PC never authenticates;
 * Windows sends the same). Commands that come:
 *
 *   0x02 announce (who it is)    0x03 status (a heartbeat)
 *   0x07 the Xbox button: payload byte 0 bit 0
 *   0x20 input:
 *        4  sync 0x01, Menu 0x04, View 0x08, A 0x10, B 0x20, X 0x40, Y 0x80
 *        5  D-pad up 0x01, down 0x02, left 0x04, right 0x08,
 *           LB 0x10, RB 0x20, left stick 0x40, right stick 0x80
 *        6  left trigger, 8 right trigger (16-bit, 0..1023)
 *        10 left stick X, 12 Y, 14 right stick X, 16 Y (signed 16-bit, Y up)
 *
 * Series pads (045e:0b12) send a longer input packet, with the Share
 * button in bit 0 of the byte 18 from its end (as Linux's xpad reads it).
 *
 * A packet with flag 0x10 is acknowledged (01 20 <its seq> 09 00 <its
 * command> 20 <its length> 00 00 00 00 00), or the pad sends it again.
 *
 * Both are decoded into the same struct pad_raw, in the standard order
 * (rat/pad.h): buttons A B X Y LB RB Back/View Start/Menu L3 R3 Guide
 * (and Misc: Share);
 * axes left X, left Y, right X, right Y (down positive, as HID's), left
 * trigger, right trigger; the D-pad as the hat. The first packet of each
 * kind the driver does not know is logged in hex, and so is the part of a
 * GIP input packet past the 18 bytes read, when it changes (20 times at
 * most): recordings of what other pads put there.
 */

#include "rat.h"
#include "xbox.h"
#include "padfeed.h"

#define XBOXES 4

static struct xbox {
    int used;
    int type;                   /* XBOX_360 or XBOX_ONE */
    char where[24];
    uint8_t seq;                /* our packets' sequence */
    uint32_t guide;             /* GIP: the Xbox button comes on its own */
    struct pad_raw last;
    struct padfeed feed;
    uint8_t seen[32];           /* commands logged once (a bit each) */
    int share;                  /* a Series pad: Share at len - 18 */
    uint8_t tail[48];           /* GIP: the input packet past byte 18, last seen */
    int tail_len, tail_logs;
} pads[XBOXES];

static int16_t le16(const uint8_t *b)
{
    return (int16_t)(b[0] | b[1] << 8);
}

/* A stick's Y: up positive on the pad, down positive in pad_raw. */
static int16_t flip(int16_t y)
{
    return y == -32768 ? 32767 : (int16_t)-y;
}

/* A trigger of 0..max into -32768..32767. */
static int16_t trigger(int v, int max)
{
    if (v > max)
        v = max;
    return (int16_t)((int32_t)v * 65535 / max - 32768);
}

static void log_once(struct xbox *x, const uint8_t *r, int len)
{
    uint8_t cmd = r[0];
    if (x->seen[cmd >> 3] & (1u << (cmd & 7)))
        return;
    x->seen[cmd >> 3] |= (uint8_t)(1u << (cmd & 7));
    char line[3 * 32 + 1];
    int o = 0;
    for (int k = 0; k < len && k < 32; k++)
        o += rat_snprintf(line + o, sizeof line - (size_t)o, "%02x ", r[k]);
    line[o ? o - 1 : 0] = '\0';
    rat_printf("xhcid: %s: Xbox packet %02x (%d bytes): %s\n", x->where, cmd, len, line);
}

int xbox_attach(int type, const char *where, const char *name, uint16_t vendor, uint16_t product)
{
    for (int i = 0; i < XBOXES; i++)
        if (!pads[i].used) {
            struct xbox *x = &pads[i];
            for (unsigned k = 0; k < sizeof *x; k++)
                ((uint8_t *)x)[k] = 0;
            x->used = 1;
            x->type = type;
            rat_snprintf(x->where, sizeof x->where, "%s", where);
            x->share = type == XBOX_ONE && vendor == 0x045e && product == 0x0b12;
            struct pad_info info = { .type = type == XBOX_360 ? PAD_TYPE_XBOX360 : PAD_TYPE_XBOXONE,
                                     .flags = PAD_F_STANDARD | PAD_F_RUMBLE | PAD_F_HAT,
                                     .nbuttons = (uint8_t)(x->share ? 12 : 11), .naxes = 6,
                                     .vendor = vendor, .product = product };
            rat_snprintf(info.name, sizeof info.name, "%s", name);
            padfeed_init(&x->feed, &info, PADFEED_XBOX | (uint32_t)i);
            rat_printf("xhcid: %s: %s '%s'\n", where,
                       type == XBOX_360 ? "an Xbox 360 controller" : "an Xbox One/Series controller",
                       name);
            return i;
        }
    rat_printf("xhcid: %s: an Xbox controller, but %d are in already\n", where, XBOXES);
    return -1;
}

int xbox_init_packet(int slot, int n, uint8_t *out)
{
    if (slot < 0 || slot >= XBOXES || !pads[slot].used)
        return 0;
    struct xbox *x = &pads[slot];
    if (x->type == XBOX_360) {
        if (n == 0) {                   /* the ring: player 1's quadrant */
            out[0] = 0x01;
            out[1] = 0x03;
            out[2] = 0x06;
            return 3;
        }
        return 0;
    }
    static const uint8_t power[] = { 0x05, 0x20, 0, 0x01, 0x00 };
    static const uint8_t led[] = { 0x0a, 0x20, 0, 0x03, 0x00, 0x01, 0x14 };
    static const uint8_t auth[] = { 0x06, 0x20, 0, 0x02, 0x01, 0x00 };
    static const uint8_t *const pkt[] = { power, led, auth };
    static const int lens[] = { sizeof power, sizeof led, sizeof auth };
    if (n >= 3)
        return 0;
    for (int k = 0; k < lens[n]; k++)
        out[k] = pkt[n][k];
    out[2] = x->seq++;
    return lens[n];
}

static void decode_360(struct xbox *x, const uint8_t *r, struct pad_raw *p)
{
    (void)x;
    uint8_t b2 = r[2], b3 = r[3];
    p->buttons = (b3 & 0x10 ? PAD_A : 0) | (b3 & 0x20 ? PAD_B : 0) | (b3 & 0x40 ? PAD_X : 0) |
                 (b3 & 0x80 ? PAD_Y : 0) | (b3 & 0x01 ? PAD_LB : 0) | (b3 & 0x02 ? PAD_RB : 0) |
                 (b2 & 0x20 ? PAD_BACK : 0) | (b2 & 0x10 ? PAD_START : 0) |
                 (b2 & 0x40 ? PAD_LSTICK : 0) | (b2 & 0x80 ? PAD_RSTICK : 0) |
                 (b3 & 0x04 ? PAD_GUIDE : 0);
    p->hat = (uint8_t)((b2 & 0x01 ? PAD_HAT_UP : 0) | (b2 & 0x02 ? PAD_HAT_DOWN : 0) |
                       (b2 & 0x04 ? PAD_HAT_LEFT : 0) | (b2 & 0x08 ? PAD_HAT_RIGHT : 0));
    p->axis[0] = le16(r + 6);
    p->axis[1] = flip(le16(r + 8));
    p->axis[2] = le16(r + 10);
    p->axis[3] = flip(le16(r + 12));
    p->axis[4] = trigger(r[4], 255);
    p->axis[5] = trigger(r[5], 255);
}

static void decode_one(struct xbox *x, const uint8_t *r, struct pad_raw *p)
{
    uint8_t b4 = r[4], b5 = r[5];
    p->buttons = (b4 & 0x10 ? PAD_A : 0) | (b4 & 0x20 ? PAD_B : 0) | (b4 & 0x40 ? PAD_X : 0) |
                 (b4 & 0x80 ? PAD_Y : 0) | (b5 & 0x10 ? PAD_LB : 0) | (b5 & 0x20 ? PAD_RB : 0) |
                 (b4 & 0x08 ? PAD_BACK : 0) | (b4 & 0x04 ? PAD_START : 0) |
                 (b5 & 0x40 ? PAD_LSTICK : 0) | (b5 & 0x80 ? PAD_RSTICK : 0) | x->guide;
    p->hat = (uint8_t)((b5 & 0x01 ? PAD_HAT_UP : 0) | (b5 & 0x02 ? PAD_HAT_DOWN : 0) |
                       (b5 & 0x04 ? PAD_HAT_LEFT : 0) | (b5 & 0x08 ? PAD_HAT_RIGHT : 0));
    p->axis[0] = le16(r + 10);
    p->axis[1] = flip(le16(r + 12));
    p->axis[2] = le16(r + 14);
    p->axis[3] = flip(le16(r + 16));
    p->axis[4] = trigger(r[6] | r[7] << 8, 1023);
    p->axis[5] = trigger(r[8] | r[9] << 8, 1023);
}

/* GIP input past byte 18: Share on a Series pad; logged when it changes. */
static void gip_tail(struct xbox *x, const uint8_t *r, int len, struct pad_raw *p)
{
    if (x->share && len >= 36 && (r[len - 18] & 0x01))
        p->buttons |= PAD_MISC;
    int n = len - 18;
    if (n > (int)sizeof x->tail)
        n = (int)sizeof x->tail;
    if (n <= 0 || (n == x->tail_len && !memcmp(x->tail, r + 18, (size_t)n)))
        return;
    memcpy(x->tail, r + 18, (size_t)n);
    x->tail_len = n;
    if (x->tail_logs >= 20)
        return;
    x->tail_logs++;
    char line[3 * 48 + 1];
    int o = 0;
    for (int k = 0; k < n; k++)
        o += rat_snprintf(line + o, sizeof line - (size_t)o, "%02x ", x->tail[k]);
    line[o ? o - 1 : 0] = '\0';
    rat_printf("xhcid: %s: Xbox input (%d bytes), past 18: %s\n", x->where, len, line);
}

static void changed(struct xbox *x, const struct pad_raw *p)
{
    x->last = *p;
    padfeed_state(&x->feed, p);
}

int xbox_report(int slot, const uint8_t *r, int len, uint8_t *reply)
{
    if (slot < 0 || slot >= XBOXES || !pads[slot].used || len < 4)
        return 0;
    struct xbox *x = &pads[slot];
    struct pad_raw p = x->last;
    p.nbuttons = (uint8_t)(x->share ? 12 : 11);
    p.naxes = 6;
    if (x->type == XBOX_360) {
        if (r[0] != 0x00 || len < 14) {
            log_once(x, r, len);        /* LED state, headset, ... */
            return 0;
        }
        decode_360(x, r, &p);
        changed(x, &p);
        return 0;
    }
    int ack = 0;
    if (r[1] & 0x10) {                  /* acknowledge it */
        reply[0] = 0x01;
        reply[1] = 0x20;
        reply[2] = r[2];
        reply[3] = 0x09;
        reply[4] = 0x00;
        reply[5] = r[0];
        reply[6] = 0x20;
        reply[7] = r[3];
        for (int k = 8; k < 13; k++)
            reply[k] = 0;
        ack = 13;
    }
    if (r[0] == 0x20 && len >= 18) {
        decode_one(x, r, &p);
        gip_tail(x, r, len, &p);
        changed(x, &p);
    } else if (r[0] == 0x07 && len >= 5) {
        x->guide = r[4] & 0x01 ? PAD_GUIDE : 0;
        p.buttons = (p.buttons & ~PAD_GUIDE) | x->guide;
        changed(x, &p);
    } else {
        log_once(x, r, len);            /* (status, 0x03, comes every few seconds) */
    }
    return ack;
}

int xbox_rumble(int slot, uint16_t strong, uint16_t weak, uint8_t *out)
{
    if (slot < 0 || slot >= XBOXES || !pads[slot].used)
        return 0;
    struct xbox *x = &pads[slot];
    if (x->type == XBOX_360) {
        static const uint8_t p[8] = { 0x00, 0x08, 0x00, 0, 0, 0x00, 0x00, 0x00 };
        for (int k = 0; k < 8; k++)
            out[k] = p[k];
        out[3] = (uint8_t)(strong >> 8);
        out[4] = (uint8_t)(weak >> 8);
        return 8;
    }
    /* GIP: all motors (0x0f; the triggers' own at 0), strength 0..127,
       on for 255 x 10 ms, repeated 255 times: inputd stops it */
    const uint8_t p[13] = { 0x09, 0x00, x->seq++, 0x09, 0x00, 0x0F, 0x00, 0x00,
                            (uint8_t)(strong / 512), (uint8_t)(weak / 512), 0xFF, 0x00, 0xFF };
    for (int k = 0; k < 13; k++)
        out[k] = p[k];
    return 13;
}

void xbox_detach(int slot)
{
    if (slot < 0 || slot >= XBOXES || !pads[slot].used)
        return;
    rat_printf("xhcid: %s: the Xbox controller is gone\n", pads[slot].where);
    padfeed_detach(&pads[slot].feed);
    pads[slot].used = 0;
}
