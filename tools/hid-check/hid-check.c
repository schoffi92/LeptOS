/*
 * hid-check: the HID report descriptor parser (src/user/lib/hidparse.c) on
 * the build machine, against descriptors and reports with known answers;
 * and the mappings to the standard layout (src/user/lib/padmap.c).
 *
 * The descriptors are written here item by item to the layouts the HID
 * specification and the devices use (a cheap USB pad, the DualShock 4's
 * report 1, a flight stick with signed 10-bit axes, a pad with D-pad
 * buttons and an array of buttons, a boot keyboard), not dumped from real
 * devices; recordings of real pads join them as they are made (xhcid logs
 * each pad's descriptor).
 *
 *   make hid-check     (prints each check; exits 1 if any fails)
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../src/user/lib/hidparse.c"
#include "../../src/user/lib/padmap.c"

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("hid-check: %s %s\n", ok ? "PASS" : "FAIL", what);
}

/* ---- items ---- */
#define USAGE_PAGE(p)   0x05, (p)
#define USAGE_PAGE2(p)  0x06, (p) & 0xFF, (p) >> 8
#define USAGE(u)        0x09, (u)
#define USAGE_MIN(u)    0x19, (u)
#define USAGE_MAX(u)    0x29, (u)
#define LOG_MIN(v)      0x15, (uint8_t)(v)
#define LOG_MAX(v)      0x25, (uint8_t)(v)
#define LOG_MIN2(v)     0x16, (v) & 0xFF, ((v) >> 8) & 0xFF
#define LOG_MAX2(v)     0x26, (v) & 0xFF, ((v) >> 8) & 0xFF
#define REPORT_SIZE(n)  0x75, (n)
#define REPORT_COUNT(n) 0x95, (n)
#define REPORT_ID(n)    0x85, (n)
#define INPUT(f)        0x81, (f)
#define OUTPUT(f)       0x91, (f)
#define COLLECTION(t)   0xA1, (t)
#define END_COLLECTION  0xC0
#define PUSH            0xA4
#define POP             0xB4

#define DATA_VAR_ABS    0x02
#define CONST           0x01
#define DATA_VAR_NULL   0x42
#define DATA_ARRAY      0x00

/* A cheap USB pad (the DragonRise kind): 4 axes of a byte, a hat in 4
   bits with a null state, 12 buttons, a byte of padding. 7 bytes, no id. */
static const uint8_t cheap_pad[] = {
    USAGE_PAGE(0x01), USAGE(0x04),              /* Generic Desktop, Joystick */
    COLLECTION(0x01),
      COLLECTION(0x02),                         /* Logical */
        LOG_MIN(0), LOG_MAX2(255),
        REPORT_SIZE(8), REPORT_COUNT(4),
        USAGE(0x30), USAGE(0x31), USAGE(0x32), USAGE(0x35),     /* X Y Z Rz */
        INPUT(DATA_VAR_ABS),
        LOG_MIN(0), LOG_MAX(7), REPORT_SIZE(4), REPORT_COUNT(1),
        USAGE(0x39), INPUT(DATA_VAR_NULL),      /* hat */
        USAGE_PAGE(0x09), USAGE_MIN(1), USAGE_MAX(12),
        LOG_MIN(0), LOG_MAX(1), REPORT_SIZE(1), REPORT_COUNT(12),
        INPUT(DATA_VAR_ABS),
        REPORT_SIZE(1), REPORT_COUNT(8), INPUT(CONST),
      END_COLLECTION,
    END_COLLECTION,
};

/* The DualShock 4's report 1 layout: X Y Z Rz (the sticks, a byte each),
   the hat in 4 bits, 14 buttons, a 6-bit counter (vendor), then Rx and Ry
   (the triggers), then vendor data; and an output report 5 (rumble, the
   light bar). */
static const uint8_t ds4_like[] = {
    USAGE_PAGE(0x01), USAGE(0x05),              /* Gamepad */
    COLLECTION(0x01),
      REPORT_ID(0x01),
      USAGE(0x30), USAGE(0x31), USAGE(0x32), USAGE(0x35),
      LOG_MIN(0), LOG_MAX2(255), REPORT_SIZE(8), REPORT_COUNT(4),
      INPUT(DATA_VAR_ABS),
      USAGE(0x39), LOG_MIN(0), LOG_MAX(7), REPORT_SIZE(4), REPORT_COUNT(1),
      INPUT(DATA_VAR_NULL),
      USAGE_PAGE(0x09), USAGE_MIN(1), USAGE_MAX(14),
      LOG_MIN(0), LOG_MAX(1), REPORT_SIZE(1), REPORT_COUNT(14),
      INPUT(DATA_VAR_ABS),
      USAGE_PAGE2(0xFF00), USAGE(0x20), REPORT_SIZE(6), REPORT_COUNT(1),
      LOG_MIN(0), LOG_MAX(0x3F), INPUT(DATA_VAR_ABS),
      USAGE_PAGE(0x01), USAGE(0x33), USAGE(0x34),
      LOG_MIN(0), LOG_MAX2(255), REPORT_SIZE(8), REPORT_COUNT(2),
      INPUT(DATA_VAR_ABS),
      USAGE_PAGE2(0xFF00), USAGE(0x21), REPORT_COUNT(54), INPUT(DATA_VAR_ABS),
      REPORT_ID(0x05), USAGE(0x22), REPORT_COUNT(31), OUTPUT(DATA_VAR_ABS),
    END_COLLECTION,
};

/* A flight stick: X and Y signed 10 bits (-512..511), a twist (Rz) and a
   throttle slider of a byte, a hat in 4 bits, 8 buttons; X and Y inside a
   Physical collection pushed and popped around. */
static const uint8_t flight_stick[] = {
    USAGE_PAGE(0x01), USAGE(0x04),
    COLLECTION(0x01),
      PUSH,
        USAGE(0x01), COLLECTION(0x00),          /* Pointer, Physical */
          USAGE(0x30), USAGE(0x31),
          LOG_MIN2(-512), LOG_MAX2(511), REPORT_SIZE(10), REPORT_COUNT(2),
          INPUT(DATA_VAR_ABS),
        END_COLLECTION,
      POP,
      REPORT_SIZE(4), REPORT_COUNT(1), INPUT(CONST),          /* to a byte boundary */
      USAGE(0x35), USAGE(0x36),
      LOG_MIN(0), LOG_MAX2(255), REPORT_SIZE(8), REPORT_COUNT(2),
      INPUT(DATA_VAR_ABS),
      USAGE(0x39), LOG_MIN(1), LOG_MAX(8), REPORT_SIZE(4), REPORT_COUNT(1),
      INPUT(DATA_VAR_NULL),
      USAGE_PAGE(0x09), USAGE_MIN(1), USAGE_MAX(8), LOG_MIN(0), LOG_MAX(1),
      REPORT_SIZE(1), REPORT_COUNT(8), INPUT(DATA_VAR_ABS),
      REPORT_SIZE(4), REPORT_COUNT(1), INPUT(CONST),
    END_COLLECTION,
};

/* A pad with the D-pad as four buttons of Generic Desktop (0x90-0x93) and
   its buttons as an array of two slots (pressed buttons by number), and a
   wheel axis of the Simulation page with report id 3. */
static const uint8_t odd_pad[] = {
    USAGE_PAGE(0x01), USAGE(0x05),
    COLLECTION(0x01),
      REPORT_ID(0x03),
      USAGE(0x90), USAGE(0x91), USAGE(0x92), USAGE(0x93),
      LOG_MIN(0), LOG_MAX(1), REPORT_SIZE(1), REPORT_COUNT(4),
      INPUT(DATA_VAR_ABS),
      REPORT_COUNT(4), INPUT(CONST),
      USAGE_PAGE(0x09), USAGE_MIN(1), USAGE_MAX(10),
      LOG_MIN(1), LOG_MAX(10), REPORT_SIZE(8), REPORT_COUNT(2),
      INPUT(DATA_ARRAY),
      USAGE_PAGE(0x02), USAGE(0xC8),            /* Simulation: steering */
      LOG_MIN(-127), LOG_MAX(127), REPORT_SIZE(8), REPORT_COUNT(1),
      INPUT(DATA_VAR_ABS),
    END_COLLECTION,
};

/* A boot keyboard: no pad in it. */
static const uint8_t keyboard[] = {
    USAGE_PAGE(0x01), USAGE(0x06), COLLECTION(0x01),
      USAGE_PAGE(0x07), USAGE_MIN(0xE0), USAGE_MAX(0xE7), LOG_MIN(0), LOG_MAX(1),
      REPORT_SIZE(1), REPORT_COUNT(8), INPUT(DATA_VAR_ABS),
      REPORT_SIZE(8), REPORT_COUNT(1), INPUT(CONST),
      USAGE_PAGE(0x08), USAGE_MIN(1), USAGE_MAX(5), REPORT_SIZE(1), REPORT_COUNT(5),
      OUTPUT(DATA_VAR_ABS), REPORT_SIZE(3), REPORT_COUNT(1), OUTPUT(CONST),
      USAGE_PAGE(0x07), USAGE_MIN(0), USAGE_MAX(0xFF), LOG_MIN(0), LOG_MAX2(255),
      REPORT_SIZE(8), REPORT_COUNT(6), INPUT(DATA_ARRAY),
    END_COLLECTION,
};

static struct hid_desc d;
static struct hid_pad p;
static struct pad_raw r;

static int decode(const uint8_t *rep, int len)
{
    return hid_pad_decode(&d, &p, rep, len, &r);
}

/* lib/padmap: the DS4 layout through the built-in table, and the syntax. */
static void check_padmap(void)
{
    struct padmap m;
    struct pad_raw s;
    const struct padmap_known *k = padmap_builtin(0x054c, 0x09cc);
    check(k && k->type == PAD_TYPE_PS4, "padmap: 054c:09cc is a DualShock 4");
    check(padmap_builtin(0x054c, 0x0ce6) && padmap_builtin(0x054c, 0x0ce6)->type == PAD_TYPE_PS5,
          "padmap: 054c:0ce6 is a DualSense");
    check(!padmap_builtin(0x1234, 0x5678), "padmap: an unknown pad is not in the table");
    check(k && padmap_parse(k->mapping, &m) == 0 && !m.has_dpad, "padmap: the Sony mapping parses");

    /* a DS4 report through the parser and the mapping */
    hid_parse(ds4_like, sizeof ds4_like, &d);
    hid_pad(&d, &p);
    uint8_t rep[64] = { 0x01, 0x00, 0xFF, 0x80, 0xFF, 0x02 };   /* LX left, LY down, RY down;
                                                                  hat 2: right */
    rep[5] |= 0x20 | 0x10;                  /* cross (b1), square (b0) */
    rep[6] = 0x01 | 0x10 | 0x40;            /* L1 (b4), share (b8), L3 (b10) */
    rep[7] = 0x02;                          /* touchpad (b13: bit 1 of byte 7's buttons) */
    rep[8] = 0xFF;                          /* L2 full */
    rep[9] = 0x00;                          /* R2 released */
    decode(rep, 64);
    padmap_apply(&m, &r, &s);
    char what[200];
    snprintf(what, sizeof what, "padmap: DS4: cross A, square X, L1 LB, share Back, L3, touchpad "
             "Misc (%08x)", s.buttons);
    check(s.buttons == (PAD_A | PAD_X | PAD_LB | PAD_BACK | PAD_LSTICK | PAD_MISC), what);
    snprintf(what, sizeof what, "padmap: DS4: LX %d LY %d RX %d RY %d LT %d RT %d, hat right",
             s.axis[0], s.axis[1], s.axis[2], s.axis[3], s.axis[4], s.axis[5]);
    check(s.axis[PAD_AXIS_LX] == -32768 && s.axis[PAD_AXIS_LY] == 32767 &&
              s.axis[PAD_AXIS_RY] == 32767 && s.axis[PAD_AXIS_LT] == 32767 &&
              s.axis[PAD_AXIS_RT] == -32768 && s.hat == PAD_HAT_RIGHT,
          what);
    check(s.nbuttons == 12 && s.naxes == 6, "padmap: the standard 12 buttons, 6 axes");

    /* the syntax */
    check(padmap_parse("030000004c050000c405000000010000,PS4 Controller,a:b1,platform:Linux,"
                       "crc:1a2b,touchpad:b13,", &m) == 0 && m.button[0].kind == 1 &&
              m.button[0].index == 1,
          "padmap: a GUID, a name, platform:, crc:, touchpad: are passed over");
    check(padmap_parse("a:q1", &m) < 0 && padmap_parse("a:b", &m) < 0 &&
              padmap_parse("leftx:a9", &m) < 0 && padmap_parse("dpup:h1.1", &m) < 0 &&
              padmap_parse("a:b1x", &m) < 0,
          "padmap: malformed sources are refused");

    struct pad_raw in = { 0 };
    padmap_parse("lefttrigger:+a2,righttrigger:-a2,lefty:a1~,dpup:b12,dpdown:h0.4,"
                 "dpleft:-a0,dpright:+a0,a:b0", &m);
    in.axis[2] = 32767;
    in.axis[1] = 1000;
    in.axis[0] = -30000;
    in.buttons = 1u << 12;
    in.hat = PAD_HAT_DOWN | PAD_HAT_LEFT;
    padmap_apply(&m, &in, &s);
    snprintf(what, sizeof what, "padmap: +a2 full LT %d, -a2 then RT %d, a1~ LY %d",
             s.axis[PAD_AXIS_LT], s.axis[PAD_AXIS_RT], s.axis[PAD_AXIS_LY]);
    check(s.axis[PAD_AXIS_LT] == 32767 && s.axis[PAD_AXIS_RT] <= -32767 &&
              s.axis[PAD_AXIS_LY] == -1000, what);
    snprintf(what, sizeof what, "padmap: D-pad from a button, the hat and an axis's halves "
             "(hat %x)", s.hat);
    check(s.hat == (PAD_HAT_UP | PAD_HAT_DOWN | PAD_HAT_LEFT), what);
    check(s.axis[PAD_AXIS_LX] == 0 && s.buttons == 0,
          "padmap: targets left out stay at rest");

    padmap_parse(padmap_builtin(0x046d, 0xc216)->mapping, &m);
    memset(&in, 0, sizeof in);
    in.buttons = 1u << 6;                   /* LT, a button on this pad */
    padmap_apply(&m, &in, &s);
    check(s.axis[PAD_AXIS_LT] == 32767 && s.axis[PAD_AXIS_RT] == -32768,
          "padmap: Logitech D mode: a trigger made of a button");
}

int main(void)
{
    char what[160];

    /* the cheap pad */
    check(hid_parse(cheap_pad, sizeof cheap_pad, &d) == 0 && !d.has_ids && d.in_bits[0] == 56,
          "cheap pad: parsed, no ids, a 7-byte report");
    check(hid_pad(&d, &p) == 0 && p.app == 0x00010004 && p.nbuttons == 12 && p.naxes == 4 &&
              p.hat >= 0, "cheap pad: a joystick, 12 buttons, 4 axes, a hat");
    check(p.axis_usage[0] == 0x10030 && p.axis_usage[1] == 0x10031 && p.axis_usage[2] == 0x10032 &&
              p.axis_usage[3] == 0x10035, "cheap pad: axes in order X Y Z Rz");
    {
        /* sticks at rest (0x80), hat at rest (15: outside 0..7), nothing pressed */
        const uint8_t rest[7] = { 0x80, 0x80, 0x80, 0x80, 0x0F, 0x00, 0x00 };
        check(decode(rest, 7) == 0 && r.buttons == 0 && r.hat == PAD_HAT_CENTERED &&
                  r.axis[0] == 128 && r.axis[3] == 128,
              "cheap pad at rest: no buttons, the hat centred, axes near 0");
        /* X full left, Y full down, hat 3 (down-right), buttons 1 and 4 (the
           high nibble of byte 4) and 12 (bit 7 of byte 5) */
        const uint8_t moved[7] = { 0x00, 0xFF, 0x80, 0x80, 0x93, 0x80, 0x00 };
        int ok = decode(moved, 7) == 0;
        snprintf(what, sizeof what, "cheap pad moved: X -32768 (%d), Y 32767 (%d), hat down-right, "
                 "buttons 1 4 12 (%08x)", r.axis[0], r.axis[1], r.buttons);
        check(ok && r.axis[0] == -32768 && r.axis[1] == 32767 &&
                  r.hat == (PAD_HAT_DOWN | PAD_HAT_RIGHT) && r.buttons == 0x809, what);
    }

    /* the DualShock 4 layout */
    check(hid_parse(ds4_like, sizeof ds4_like, &d) == 0 && d.has_ids && d.in_bits[1] == 63 * 8 &&
              d.out_bits[5] == 31 * 8, "DS4 layout: report 1 of 63 bytes, output report 5 of 31");
    check(hid_pad(&d, &p) == 0 && p.app == 0x00010005 && p.report_id == 1 && p.nbuttons == 14 &&
              p.naxes == 6, "DS4 layout: a gamepad in report 1, 14 buttons, 6 axes");
    check(p.axis_usage[3] == 0x10033 && p.axis_usage[4] == 0x10034 && p.axis_usage[5] == 0x10035,
          "DS4 layout: the triggers (Rx, Ry) rank before Rz");
    {
        uint8_t rep[64] = { 0x01, 0x80, 0x80, 0x80, 0x80, 0x08 };  /* hat 8: at rest */
        rep[8] = 0x00;
        rep[9] = 0xFF;                          /* L2 released, R2 full */
        rep[5] |= 0x20;                         /* button 2 (cross): bit 5 of byte 5 */
        rep[6] = 0x40;                          /* button 11 */
        int ok = decode(rep, 64) == 0;
        snprintf(what, sizeof what, "DS4 layout: buttons 2 and 11 (%08x), L2 -32768 (%d), R2 32767 "
                 "(%d), hat centred", r.buttons, r.axis[3], r.axis[4]);
        check(ok && r.buttons == ((1u << 1) | (1u << 10)) && r.axis[3] == -32768 &&
                  r.axis[4] == 32767 && r.hat == 0, what);
        rep[0] = 0x11;
        check(decode(rep, 64) < 0, "DS4 layout: another report id is not the pad's");
    }

    /* the flight stick */
    check(hid_parse(flight_stick, sizeof flight_stick, &d) == 0 && d.in_bits[0] == 56,
          "flight stick: parsed, Push/Pop and a Physical collection, 7 bytes");
    check(hid_pad(&d, &p) == 0 && p.naxes == 4 && p.nbuttons == 8 &&
              p.axis_usage[2] == 0x10035 && p.axis_usage[3] == 0x10036,
          "flight stick: X Y Rz Slider, 8 buttons");
    {
        /* X = -512 (0x200 in 10 bits), Y = 511 (0x1FF): bits 0-9 and 10-19 */
        uint32_t xy = 0x200u | 0x1FFu << 10;
        uint8_t rep[7] = { (uint8_t)xy, (uint8_t)(xy >> 8), (uint8_t)(xy >> 16), 0x80, 0xFF,
                           0x01 | 0x10, 0 };    /* hat 1 (up: its range starts at 1), button 1 */
        int ok = decode(rep, 7) == 0;
        snprintf(what, sizeof what, "flight stick: signed X -512 -> %d, Y 511 -> %d, throttle %d, "
                 "hat up, button 1", r.axis[0], r.axis[1], r.axis[3]);
        check(ok && r.axis[0] == -32768 && r.axis[1] == 32767 && r.axis[3] == 32767 &&
                  r.hat == PAD_HAT_UP && r.buttons == 1, what);
    }

    /* D-pad buttons, a button array, a Simulation axis */
    check(hid_parse(odd_pad, sizeof odd_pad, &d) == 0 && hid_pad(&d, &p) == 0 &&
              p.nbuttons == 10 && p.naxes == 1 && p.axis_usage[0] == 0x200C8 && p.dpad[0] >= 0,
          "odd pad: D-pad buttons, a 10-button array, steering");
    {
        const uint8_t rep[5] = { 0x03, 0x05, 3, 10, 0x81 };    /* up+right, buttons 3 and 10, -127 */
        int ok = decode(rep, 5) == 0;
        snprintf(what, sizeof what, "odd pad: hat up+right (%x), buttons 3 10 (%08x), steering "
                 "full left (%d)", r.hat, r.buttons, r.axis[0]);
        check(ok && r.hat == (PAD_HAT_UP | PAD_HAT_RIGHT) &&
                  r.buttons == ((1u << 2) | (1u << 9)) && r.axis[0] == -32768, what);
        const uint8_t none[5] = { 0x03, 0x00, 0, 0, 0x00 };    /* array slots 0: none */
        check(decode(none, 5) == 0 && r.buttons == 0 && r.hat == 0,
              "odd pad: empty array slots are no buttons");
    }

    /* no pad, and broken descriptors */
    check(hid_parse(keyboard, sizeof keyboard, &d) == 0 && hid_pad(&d, &p) < 0,
          "boot keyboard: parsed, no pad in it");
    check(hid_parse(cheap_pad, sizeof cheap_pad - 1, &d) < 0,
          "a descriptor cut short (a collection left open): refused");
    {
        const uint8_t cut_item[] = { USAGE_PAGE(0x01), 0x26, 0xFF };   /* 2 data bytes, 1 there */
        const uint8_t pop[] = { POP };
        const uint8_t end[] = { END_COLLECTION };
        const uint8_t huge[] = { USAGE_PAGE(0x01), USAGE(0x05), COLLECTION(1), REPORT_SIZE(32),
                                 0x96, 0x00, 0x02, INPUT(DATA_VAR_ABS), END_COLLECTION };
        check(hid_parse(cut_item, sizeof cut_item, &d) < 0, "an item running past the end: refused");
        check(hid_parse(pop, sizeof pop, &d) < 0, "Pop without Push: refused");
        check(hid_parse(end, sizeof end, &d) < 0, "End Collection without Collection: refused");
        check(hid_parse(huge, sizeof huge, &d) < 0, "a report over 1 KiB: refused");
    }

    check_padmap();

    printf("hid-check: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed", checks,
           failures);
    return failures ? 1 : 0;
}
