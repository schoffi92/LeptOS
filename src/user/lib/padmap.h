#pragma once

#include <stdint.h>
#include <rat/pad.h>

/*
 * padmap - a pad's raw state (struct pad_raw, as its driver reads it) into
 * the standard layout (rat/pad.h: A B X Y, shoulders, Back, Start, sticks
 * pressed, Guide, Misc; left and right stick, triggers; the D-pad as the
 * hat).
 *
 * A mapping is written as SDL's gamecontrollerdb writes one, a list of
 * target:source pairs:
 *
 *   a:b1,b:b2,x:b0,y:b3,leftshoulder:b4,rightshoulder:b5,back:b8,
 *   start:b9,leftstick:b10,rightstick:b11,guide:b12,misc1:b13,
 *   leftx:a0,lefty:a1,rightx:a2,righty:a5,lefttrigger:a3,
 *   righttrigger:a4,dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8
 *
 * Sources: bN a raw button (N from 0), aN a raw axis, +aN / -aN half of
 * one (a trigger on a stick's axis, or a D-pad made of two axes), aN~ an
 * axis turned round, h0.M the hat's bits M (rat/pad.h's PAD_HAT_*). The
 * numbers are LeptOS's raw ones (lib/hidparse: button usage - 1; axes X Y
 * Z Rx Ry Rz sliders ... in that order), not those of SDL on another
 * system. A target left out stays released; with no dp* target the raw
 * hat is the D-pad. Unknown targets and other keys (platform:, crc:) are
 * passed over, so lines can be shared with SDL's format.
 */

#define PADMAP_BUTTONS 12           /* PAD_A .. PAD_MISC */
#define PADMAP_AXES    6            /* PAD_AXIS_LX .. PAD_AXIS_RT */

struct padmap_src {
    uint8_t kind;                   /* 0 none, 1 button, 2 axis, 3 hat */
    uint8_t index;                  /* button or axis number; hat: its bits */
    int8_t half;                    /* axis: 0 all of it, +1 / -1 a half */
    uint8_t invert;                 /* axis: turned round (~) */
};

struct padmap {
    struct padmap_src button[PADMAP_BUTTONS];
    struct padmap_src dpad[4];      /* up, right, down, left (PAD_HAT_* order) */
    struct padmap_src axis[PADMAP_AXES];
    int has_dpad;
};

/* Parse a mapping string; 0, or -1 when a pair is malformed. */
int padmap_parse(const char *s, struct padmap *m);

/* The standard state from a raw one. */
void padmap_apply(const struct padmap *m, const struct pad_raw *raw, struct pad_raw *out);

/* The built-in table, by USB id: the mapping and the pad's type
   (PAD_TYPE_*), or NULL for a pad it does not know. */
struct padmap_known {
    uint16_t vendor, product;
    uint8_t type;                   /* PAD_TYPE_* */
    const char *name;               /* what it is, for the log */
    const char *mapping;
};
const struct padmap_known *padmap_builtin(uint16_t vendor, uint16_t product);
