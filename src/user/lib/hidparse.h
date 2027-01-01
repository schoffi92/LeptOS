#pragma once

/*
 * hidparse - HID report descriptors, and the pads and joysticks they
 * describe.
 *
 * A HID device (class 3) says in its report descriptor what its reports
 * hold, bit by bit: a list of short items, each a tag and 0, 1, 2 or 4
 * bytes of data. Three kinds:
 *
 *   Main    Input, Output, Feature: "here come count fields of size bits
 *           each", described by the state the items before it set up;
 *           Collection / End Collection group them (an Application
 *           collection is a whole device: a Gamepad, a Keyboard...).
 *   Global  state that stays until changed: the usage page (what the
 *           usage numbers mean: 1 Generic Desktop, 9 Button...), logical
 *           minimum and maximum (the range a field's value has), report
 *           size and count, report id (a device with several reports puts
 *           one byte in front of each), Push and Pop of all of it.
 *   Local   state for the next Main item only: the usages (one each, or
 *           a range Usage Minimum..Maximum) the fields stand for.
 *
 * hid_parse walks the items and lists every Input field with its usage,
 * report id, bit place and range. hid_pad picks out of that list what a
 * pad or joystick has (the Application collection Joystick, Gamepad or
 * Multi-axis Controller): its buttons (page 9), axes (X, Y, Z, Rx, Ry, Rz,
 * sliders, dials, wheel; the Simulation page's throttle, brake,
 * accelerator, steering, rudder) and hat switch. hid_pad_decode turns a
 * report into a struct pad_raw (rat/pad.h): the buttons as bits, the
 * axes scaled to -32768..32767, the hat as a direction.
 *
 * It uses nothing but memset: the same file builds into xhcid and, for
 * make hid-check, on the build machine.
 */

#include <stdint.h>
#include <rat/pad.h>

#define HID_FIELDS_MAX 96       /* Input fields kept (a pad has 20-40) */

enum {
    HID_F_CONSTANT = 0x01,      /* padding: no data */
    HID_F_VARIABLE = 0x02,      /* one value per usage (else an array of usage indexes) */
    HID_F_RELATIVE = 0x04,      /* a change (a mouse), not a position */
    HID_F_NULL     = 0x40,      /* a value outside the range means "none" (a hat at rest) */
};

struct hid_field {
    uint8_t report_id;          /* 0: the device has one report, with no id byte */
    uint8_t flags;              /* HID_F_* */
    uint16_t usage_page;
    uint16_t usage;             /* a variable field's usage; an array's first */
    uint16_t usage_max;         /* an array: the last usage its indexes stand for */
    uint16_t bit;               /* where it starts, after the id byte */
    uint8_t size;               /* bits, 1..32 */
    uint8_t array;              /* an array field (not a variable) */
    int32_t min, max;           /* logical range */
    uint32_t app;               /* its Application collection: page << 16 | usage */
};

struct hid_desc {
    struct hid_field f[HID_FIELDS_MAX];
    int n;
    int truncated;              /* more fields than HID_FIELDS_MAX */
    int has_ids;                /* reports start with an id byte */
    uint16_t in_bits[256];      /* each report id's Input length, in bits */
    uint16_t out_bits[256];     /* and Output's (rumble, LEDs) */
};

/* 0, or -1 if the descriptor is broken (an item running past the end, Pop
   without Push, End Collection without Collection, a report over 1 KiB). */
int hid_parse(const uint8_t *desc, int len, struct hid_desc *d);

/* A pad's (or joystick's) fields: indexes into hid_desc.f. */
#define HID_PAD_BUTTONS PAD_RAW_BUTTONS
#define HID_PAD_AXES    PAD_RAW_AXES

struct hid_pad {
    uint8_t report_id;          /* the report the pad's fields are in */
    uint32_t app;               /* Joystick, Gamepad or Multi-axis */
    int nbuttons, naxes;
    int16_t button[HID_PAD_BUTTONS];    /* field per button (bit n), -1 none */
    int16_t axis[HID_PAD_AXES];         /* field per axis: X, Y, Z, Rx, Ry, Rz, sliders,
                                           dials, wheel, then the Simulation page's */
    uint32_t axis_usage[HID_PAD_AXES];  /* page << 16 | usage */
    int16_t hat;                        /* the hat switch's field, -1 none */
    int16_t dpad[4];                    /* D-pad buttons (Generic Desktop 0x90-0x93:
                                           up, down, right, left), -1 none */
    int16_t button_array[4];            /* fields listing pressed buttons, -1 none */
};

/* Is there a pad in the descriptor? 0 with *p filled, or -1. */
int hid_pad(const struct hid_desc *d, struct hid_pad *p);

/* One Input report (with its id byte when the device has ids) into *out.
   0, or -1 if it is not the pad's report or too short. */
int hid_pad_decode(const struct hid_desc *d, const struct hid_pad *p, const uint8_t *report,
                   int len, struct pad_raw *out);

/* A field's value in a report (after the id byte): sign-extended when the
   range goes below 0, as HID says. */
int32_t hid_value(const struct hid_field *f, const uint8_t *data, int bytes);
