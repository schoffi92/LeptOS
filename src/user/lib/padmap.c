/* lib/padmap.c - a pad's raw state into the standard layout (padmap.h). */

#include <stddef.h>
#include "padmap.h"

void *memset(void *dst, int c, size_t n);

/* ---- the built-in table ---- */

/* The PlayStation pads give their report as Sony laid it out: buttons
   Square Cross Circle Triangle L1 R1 L2 R2 Share/Create Options L3 R3 PS
   Touchpad (Mute); axes X Y (left stick), Z Rz (right stick), Rx Ry (L2
   and R2), which LeptOS ranks X Y Z Rx Ry Rz: a0 a1 a2, a3 a4 the
   triggers, a5 the right stick's Y. */
#define SONY "a:b1,b:b2,x:b0,y:b3,leftshoulder:b4,rightshoulder:b5,back:b8,start:b9," \
             "leftstick:b10,rightstick:b11,guide:b12,misc1:b13," \
             "leftx:a0,lefty:a1,rightx:a2,righty:a5,lefttrigger:a3,righttrigger:a4"

/* Logitech's F310 / F510 / F710 with the switch at D (DirectInput):
   X A B Y LB RB LT RT Back Start L3 R3; axes X Y Z Rz; the triggers are
   buttons. */
#define LOGITECH_D "a:b1,b:b2,x:b0,y:b3,leftshoulder:b4,rightshoulder:b5,lefttrigger:b6," \
                   "righttrigger:b7,back:b8,start:b9,leftstick:b10,rightstick:b11," \
                   "leftx:a0,lefty:a1,rightx:a2,righty:a3"

static const struct padmap_known known[] = {
    { 0x054c, 0x05c4, PAD_TYPE_PS4, "DualShock 4", SONY },
    { 0x054c, 0x09cc, PAD_TYPE_PS4, "DualShock 4 (second version)", SONY },
    { 0x054c, 0x0ba0, PAD_TYPE_PS4, "DualShock 4 USB wireless adaptor", SONY },
    { 0x054c, 0x0ce6, PAD_TYPE_PS5, "DualSense", SONY },
    { 0x054c, 0x0df2, PAD_TYPE_PS5, "DualSense Edge", SONY },
    { 0x046d, 0xc216, PAD_TYPE_MAPPED, "Logitech F310 (D mode)", LOGITECH_D },
    { 0x046d, 0xc218, PAD_TYPE_MAPPED, "Logitech F510 (D mode)", LOGITECH_D },
    { 0x046d, 0xc219, PAD_TYPE_MAPPED, "Logitech F710 (D mode)", LOGITECH_D },
};

const struct padmap_known *padmap_builtin(uint16_t vendor, uint16_t product)
{
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; i++)
        if (known[i].vendor == vendor && known[i].product == product)
            return &known[i];
    return 0;
}

/* ---- parsing ---- */

static const char *const button_names[PADMAP_BUTTONS] = {
    "a", "b", "x", "y", "leftshoulder", "rightshoulder", "back", "start",
    "leftstick", "rightstick", "guide", "misc1",
};
static const char *const dpad_names[4] = { "dpup", "dpright", "dpdown", "dpleft" };
static const char *const axis_names[PADMAP_AXES] = {
    "leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger",
};

/* Does s[0..n) spell name? */
static int is(const char *s, int n, const char *name)
{
    int k = 0;
    for (; k < n && name[k]; k++)
        if (s[k] != name[k])
            return 0;
    return k == n && !name[k];
}

static int number(const char **p, const char *end, int *v)
{
    const char *s = *p;
    int n = 0, digits = 0;
    while (s < end && *s >= '0' && *s <= '9' && digits < 4) {
        n = n * 10 + (*s++ - '0');
        digits++;
    }
    if (!digits)
        return -1;
    *p = s;
    *v = n;
    return 0;
}

/* "b3", "a2", "+a2", "-a2", "a2~", "h0.4" into *src: 0, or -1. */
static int source(const char *s, const char *end, struct padmap_src *src)
{
    memset(src, 0, sizeof *src);
    int v;
    if (s < end && (*s == '+' || *s == '-')) {
        src->half = *s == '+' ? 1 : -1;
        s++;
    }
    if (s >= end)
        return -1;
    char k = *s++;
    if (k == 'b' && !src->half) {
        if (number(&s, end, &v) < 0 || v >= PAD_RAW_BUTTONS)
            return -1;
        src->kind = 1;
        src->index = (uint8_t)v;
    } else if (k == 'a') {
        if (number(&s, end, &v) < 0 || v >= PAD_RAW_AXES)
            return -1;
        src->kind = 2;
        src->index = (uint8_t)v;
        if (s < end && *s == '~') {
            src->invert = 1;
            s++;
        }
    } else if (k == 'h' && !src->half) {
        if (number(&s, end, &v) < 0 || v != 0 || s >= end || *s++ != '.' ||
            number(&s, end, &v) < 0 || v < 1 || v > 15)
            return -1;
        src->kind = 3;
        src->index = (uint8_t)v;
    } else {
        return -1;
    }
    return s == end ? 0 : -1;
}

int padmap_parse(const char *s, struct padmap *m)
{
    memset(m, 0, sizeof *m);
    while (*s) {
        const char *key = s;
        while (*s && *s != ':' && *s != ',')
            s++;
        const char *key_end = s;
        if (*s != ':') {                /* a field without a value: a GUID, a name */
            if (*s)
                s++;
            continue;
        }
        const char *val = ++s;
        while (*s && *s != ',')
            s++;
        const char *val_end = s;
        if (*s)
            s++;
        if (key < key_end && (*key == '+' || *key == '-'))
            key++;                      /* a target half: as all of it */
        int kn = (int)(key_end - key);
        struct padmap_src *to = 0;
        for (int i = 0; i < PADMAP_BUTTONS && !to; i++)
            if (is(key, kn, button_names[i]))
                to = &m->button[i];
        for (int i = 0; i < 4 && !to; i++)
            if (is(key, kn, dpad_names[i])) {
                to = &m->dpad[i];
                m->has_dpad = 1;
            }
        for (int i = 0; i < PADMAP_AXES && !to; i++)
            if (is(key, kn, axis_names[i]))
                to = &m->axis[i];
        if (!to)
            continue;                   /* platform:, crc:, touchpad: ... */
        if (source(val, val_end, to) < 0)
            return -1;
    }
    return 0;
}

/* ---- applying ---- */

/* A source as pressed or not (buttons, the D-pad). */
static int pressed(const struct padmap_src *s, const struct pad_raw *r)
{
    switch (s->kind) {
    case 1:
        return (r->buttons >> s->index) & 1;
    case 2: {
        int v = r->axis[s->index];
        if (s->invert)
            v = -v;
        return s->half < 0 ? v < -16384 : v > 16384;
    }
    case 3:
        return (r->hat & s->index) == s->index;
    }
    return 0;
}

/* A source as an axis value; trigger: an axis at rest at -32768. */
static int16_t value(const struct padmap_src *s, const struct pad_raw *r, int trigger)
{
    int rest = trigger ? -32768 : 0;
    if (s->kind == 1 || s->kind == 3)
        return (int16_t)(pressed(s, r) ? 32767 : rest);
    if (s->kind != 2)
        return (int16_t)rest;
    int v = r->axis[s->index];
    if (s->invert)
        v = v == -32768 ? 32767 : -v;
    if (s->half) {                      /* one half, 0..32767, stretched */
        int h = s->half > 0 ? v : (v == -32768 ? 32767 : -v);
        if (h < 0)
            h = 0;
        v = trigger ? h * 2 - 32767 : h;
        if (v < -32768)
            v = -32768;
    }
    return (int16_t)v;
}

void padmap_apply(const struct padmap *m, const struct pad_raw *raw, struct pad_raw *out)
{
    memset(out, 0, sizeof *out);
    for (int i = 0; i < PADMAP_BUTTONS; i++)
        if (pressed(&m->button[i], raw))
            out->buttons |= 1u << i;
    for (int i = 0; i < PADMAP_AXES; i++)
        out->axis[i] = value(&m->axis[i], raw, i >= PAD_AXIS_LT);
    if (m->has_dpad) {
        for (int i = 0; i < 4; i++)
            if (pressed(&m->dpad[i], raw))
                out->hat |= (uint8_t)(1u << i);
    } else {
        out->hat = raw->hat;
    }
    out->nbuttons = PADMAP_BUTTONS;
    out->naxes = PADMAP_AXES;
}
