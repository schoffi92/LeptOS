/*
 * pad.c - game pads and joysticks that are HID devices, for xhcid.
 *
 * A HID interface that is not a boot keyboard or mouse says what its
 * reports hold in its report descriptor (GET_DESCRIPTOR, type 0x22, to
 * the interface). lib/hidparse reads it; if it describes a Joystick, a
 * Gamepad or a Multi-axis Controller, the interface is a pad: its
 * interrupt IN endpoint is polled like a keyboard's, in report protocol
 * (the default: SET_PROTOCOL is for boot devices only), and each report
 * is decoded into a struct pad_raw (rat/pad.h).
 *
 * A pad that lib/padmap's table knows by its USB id (the PlayStation
 * pads, a few others) is turned into the standard layout here, and the
 * PlayStation ones rumble: an output report, sent with SET_REPORT.
 *
 * The descriptor is logged in hex when a pad comes: a recording for
 * tools/hid-check. Its state goes to inputd's pad service (padfeed.c).
 */

#include "rat.h"
#include "hidparse.h"
#include "pad.h"
#include "padfeed.h"
#include "padmap.h"

#define PADS 4

static struct pad {
    int used;
    char where[24];
    struct hid_desc desc;
    struct hid_pad layout;
    struct padfeed feed;
    int mapped;                 /* the table knew it: standard layout */
    int type;                   /* PAD_TYPE_* */
    struct padmap map;
} pads[PADS];

static void hex_dump(const char *where, const uint8_t *b, int len)
{
    char line[3 * 32 + 1];
    for (int at = 0; at < len; at += 32) {
        int o = 0;
        for (int k = at; k < len && k < at + 32; k++) {
            static const char hx[] = "0123456789abcdef";
            line[o++] = hx[b[k] >> 4];
            line[o++] = hx[b[k] & 15];
            line[o++] = ' ';
        }
        line[o ? o - 1 : 0] = '\0';
        rat_printf("xhcid: %s: descriptor %03x: %s\n", where, at, line);
    }
}

int pad_attach(const char *where, const char *name, uint16_t vendor, uint16_t product,
               const uint8_t *desc, int len)
{
    int slot = -1;
    for (int i = 0; i < PADS && slot < 0; i++)
        if (!pads[i].used)
            slot = i;
    if (slot < 0) {
        rat_printf("xhcid: %s: a HID device, but %d pads are in already\n", where, PADS);
        return -1;
    }
    struct pad *p = &pads[slot];
    if (hid_parse(desc, len, &p->desc) < 0) {
        rat_printf("xhcid: %s: a HID device whose report descriptor does not parse\n", where);
        hex_dump(where, desc, len);
        return -1;
    }
    if (hid_pad(&p->desc, &p->layout) < 0)
        return -1;                      /* not a pad: something else HID */
    p->used = 1;
    rat_snprintf(p->where, sizeof p->where, "%s", where);
    struct pad_info info = { .type = PAD_TYPE_HID, .flags = p->layout.hat >= 0 ? PAD_F_HAT : 0,
                             .nbuttons = (uint8_t)p->layout.nbuttons,
                             .naxes = (uint8_t)p->layout.naxes,
                             .vendor = vendor, .product = product };
    const struct padmap_known *k = padmap_builtin(vendor, product);
    p->mapped = k && padmap_parse(k->mapping, &p->map) == 0;
    p->type = p->mapped ? k->type : PAD_TYPE_HID;
    if (p->mapped) {
        info.type = (uint8_t)k->type;
        info.flags = PAD_F_STANDARD | PAD_F_HAT;
        if (k->type == PAD_TYPE_PS4 || k->type == PAD_TYPE_PS5)
            info.flags |= PAD_F_RUMBLE;
        info.nbuttons = PADMAP_BUTTONS;
        info.naxes = PADMAP_AXES;
        rat_printf("xhcid: %s: a %s: the standard layout\n", where, k->name);
    }
    rat_snprintf(info.name, sizeof info.name, "%s", name);
    padfeed_init(&p->feed, &info, PADFEED_HID | (uint32_t)slot);
    const char *kind = p->layout.app == 0x10004 ? "joystick" : p->layout.app == 0x10005 ? "gamepad"
                                                                                      : "controller";
    rat_printf("xhcid: %s: %s '%s': %d buttons, %d axes%s%s\n", where, kind, name,
               p->layout.nbuttons, p->layout.naxes, p->layout.hat >= 0 ? ", a hat" : "",
               p->desc.truncated ? " (descriptor cut short)" : "");
    hex_dump(where, desc, len);
    return slot;
}

void pad_report(int slot, const uint8_t *report, int len)
{
    if (slot < 0 || slot >= PADS || !pads[slot].used)
        return;
    struct pad *p = &pads[slot];
    struct pad_raw r;
    if (hid_pad_decode(&p->desc, &p->layout, report, len, &r) < 0)
        return;                         /* another report of the device */
    if (p->mapped) {
        struct pad_raw std;
        padmap_apply(&p->map, &r, &std);
        r = std;
    }
    padfeed_state(&p->feed, &r);
}

int pad_rumble(int slot, uint16_t strong, uint16_t weak, uint8_t *out, int room)
{
    if (slot < 0 || slot >= PADS || !pads[slot].used || room < 64)
        return 0;
    for (int k = 0; k < 64; k++)
        out[k] = 0;
    if (pads[slot].type == PAD_TYPE_PS4) {
        /* report 5: flags (rumble 0x01, light bar 0x02), the small motor,
           the big one, the light bar's colour (a quiet blue) */
        out[0] = 0x05;
        out[1] = 0x03;
        out[4] = (uint8_t)(weak >> 8);
        out[5] = (uint8_t)(strong >> 8);
        out[8] = 0x40;
        return 32;
    }
    if (pads[slot].type == PAD_TYPE_PS5) {
        /* report 2: valid flags (compatible vibration 0x01, haptics
           select 0x02), the right (small) motor, the left (big) one */
        out[0] = 0x02;
        out[1] = 0x03;
        out[3] = (uint8_t)(weak >> 8);
        out[4] = (uint8_t)(strong >> 8);
        return 63;
    }
    return 0;
}

void pad_detach(int slot)
{
    if (slot < 0 || slot >= PADS || !pads[slot].used)
        return;
    rat_printf("xhcid: %s: the pad is gone\n", pads[slot].where);
    padfeed_detach(&pads[slot].feed);
    pads[slot].used = 0;
}
