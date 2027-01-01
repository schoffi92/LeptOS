/*
 * xbox-check: xhcid's Xbox controller driver (src/user/programs/xhcid/xbox.c)
 * on the build machine: packets in, the state it gives inputd, and the
 * packets it sends (wake-up, acknowledgements, rumble).
 *
 * The GIP packets are the ones an Xbox Series controller (045e:0b12) sent
 * through VirtualBox, as xhcid decoded them, rebuilt byte by byte: the
 * status packet is copied from the log as it is. XInput (Xbox 360) packets
 * follow its 20-byte report.
 *
 * xbox.c is compiled here as it is, against a stand-in rat.h (stub/) and
 * a stand-in padfeed that keeps what would go to inputd.
 *
 *   make xbox-check     (prints each check; exits 1 if any fails)
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../src/user/programs/xhcid/xbox.c"

/* ---- the stand-in padfeed ---- */

static struct pad_raw fed;
static int feeds, attached, detached;
static struct pad_info attached_info;

void padfeed_init(struct padfeed *f, const struct pad_info *info, uint32_t driver_slot)
{
    memset(f, 0, sizeof *f);
    f->info = *info;
    f->driver_slot = driver_slot;
    attached_info = *info;
    attached++;
}

void padfeed_state(struct padfeed *f, const struct pad_raw *r)
{
    (void)f;
    fed = *r;
    feeds++;
}

void padfeed_detach(struct padfeed *f)
{
    (void)f;
    detached++;
}

/* ---- checks ---- */

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("xbox-check: %s %s\n", ok ? "PASS" : "FAIL", what);
}

static int same(const uint8_t *a, const uint8_t *b, int n)
{
    return !memcmp(a, b, (size_t)n);
}

/* A GIP input packet: buttons, triggers 0..1023, sticks (Y up). */
static int gip_input(uint8_t *p, uint8_t seq, uint8_t b4, uint8_t b5, int lt, int rt, int lx,
                     int ly, int rx, int ry)
{
    memset(p, 0, 64);
    p[0] = 0x20;
    p[1] = 0x00;
    p[2] = seq;
    p[3] = 0x0e;
    p[4] = b4;
    p[5] = b5;
    p[6] = (uint8_t)lt, p[7] = (uint8_t)(lt >> 8);
    p[8] = (uint8_t)rt, p[9] = (uint8_t)(rt >> 8);
    p[10] = (uint8_t)lx, p[11] = (uint8_t)(lx >> 8);
    p[12] = (uint8_t)ly, p[13] = (uint8_t)(ly >> 8);
    p[14] = (uint8_t)rx, p[15] = (uint8_t)(rx >> 8);
    p[16] = (uint8_t)ry, p[17] = (uint8_t)(ry >> 8);
    return 18;
}

/* An XInput report. */
static int x360_input(uint8_t *p, uint8_t b2, uint8_t b3, int lt, int rt, int lx, int ly, int rx,
                      int ry)
{
    memset(p, 0, 64);
    p[0] = 0x00;
    p[1] = 0x14;
    p[2] = b2;
    p[3] = b3;
    p[4] = (uint8_t)lt;
    p[5] = (uint8_t)rt;
    p[6] = (uint8_t)lx, p[7] = (uint8_t)(lx >> 8);
    p[8] = (uint8_t)ly, p[9] = (uint8_t)(ly >> 8);
    p[10] = (uint8_t)rx, p[11] = (uint8_t)(rx >> 8);
    p[12] = (uint8_t)ry, p[13] = (uint8_t)(ry >> 8);
    return 20;
}

static void check_gip(void)
{
    uint8_t p[64], out[64];
    int s = xbox_attach(XBOX_ONE, "port 3", "Microsoft Controller", 0x045e, 0x0b12);
    check(s >= 0 && attached == 1, "GIP: a slot, attached");
    check(attached_info.type == PAD_TYPE_XBOXONE && attached_info.vendor == 0x045e &&
              attached_info.product == 0x0b12 && attached_info.nbuttons == 12 &&
              attached_info.naxes == 6 &&
              attached_info.flags == (PAD_F_STANDARD | PAD_F_RUMBLE | PAD_F_HAT) &&
              !strcmp(attached_info.name, "Microsoft Controller"),
          "GIP: type, USB id, buttons, axes, flags, name");

    /* the wake-up: power on, the light, authentication done; sequence 0, 1, 2 */
    static const uint8_t power[] = { 0x05, 0x20, 0x00, 0x01, 0x00 };
    static const uint8_t led[] = { 0x0a, 0x20, 0x01, 0x03, 0x00, 0x01, 0x14 };
    static const uint8_t auth[] = { 0x06, 0x20, 0x02, 0x02, 0x01, 0x00 };
    int n0 = xbox_init_packet(s, 0, out);
    check(n0 == 5 && same(out, power, 5), "GIP: power on, 05 20 00 01 00");
    int n1 = xbox_init_packet(s, 1, out);
    check(n1 == 7 && same(out, led, 7), "GIP: the light, 0a 20 01 03 00 01 14");
    int n2 = xbox_init_packet(s, 2, out);
    check(n2 == 6 && same(out, auth, 6), "GIP: authenticated, 06 20 02 02 01 00");
    check(xbox_init_packet(s, 3, out) == 0, "GIP: three wake-up packets");

    /* the status packet from the log: no state, no ack (no 0x10 flag) */
    static const uint8_t status[] = { 0x03, 0x20, 0x03, 0x04, 0x83, 0x01, 0x00, 0x00 };
    feeds = 0;
    check(xbox_report(s, status, 8, out) == 0 && feeds == 0, "GIP: status: no state, no ack");

    /* at rest, as logged: -180 564 -1280 609, triggers released */
    int n = gip_input(p, 1, 0, 0, 0, 0, -180, -564, -1280, -609);
    check(xbox_report(s, p, n, out) == 0 && feeds == 1, "GIP: input: one state, no ack");
    check(fed.buttons == 0 && fed.hat == 0 && fed.axis[PAD_AXIS_LX] == -180 &&
              fed.axis[PAD_AXIS_LY] == 564 && fed.axis[PAD_AXIS_RX] == -1280 &&
              fed.axis[PAD_AXIS_RY] == 609 && fed.axis[PAD_AXIS_LT] == -32768 &&
              fed.axis[PAD_AXIS_RT] == -32768,
          "GIP: at rest: sticks (Y turned down), triggers released");
    check(fed.nbuttons == 12 && fed.naxes == 6, "GIP: a Series pad: 12 buttons (Share), 6 axes");

    /* each face button, as the log showed them: A 1, B 2, X 4, Y 8 */
    static const struct { uint8_t b4, b5; uint32_t want; const char *what; } btn[] = {
        { 0x10, 0, PAD_A, "GIP: A" },         { 0x20, 0, PAD_B, "GIP: B" },
        { 0x40, 0, PAD_X, "GIP: X" },         { 0x80, 0, PAD_Y, "GIP: Y" },
        { 0x08, 0, PAD_BACK, "GIP: View" },   { 0x04, 0, PAD_START, "GIP: Menu" },
        { 0, 0x10, PAD_LB, "GIP: LB" },       { 0, 0x20, PAD_RB, "GIP: RB" },
        { 0, 0x40, PAD_LSTICK, "GIP: left stick in" },
        { 0, 0x80, PAD_RSTICK, "GIP: right stick in" },
    };
    for (unsigned k = 0; k < sizeof btn / sizeof btn[0]; k++) {
        n = gip_input(p, (uint8_t)(2 + k), btn[k].b4, btn[k].b5, 0, 0, 0, 0, 0, 0);
        xbox_report(s, p, n, out);
        check(fed.buttons == btn[k].want && fed.hat == 0, btn[k].what);
    }
    n = gip_input(p, 20, 0x01, 0, 0, 0, 0, 0, 0, 0);
    xbox_report(s, p, n, out);
    check(fed.buttons == 0, "GIP: the sync bit is no button");

    /* the D-pad: up 1, down 2, left 4, right 8 into the hat */
    static const struct { uint8_t b5, hat; const char *what; } dpad[] = {
        { 0x01, PAD_HAT_UP, "GIP: D-pad up" },
        { 0x02, PAD_HAT_DOWN, "GIP: D-pad down" },
        { 0x04, PAD_HAT_LEFT, "GIP: D-pad left" },
        { 0x08, PAD_HAT_RIGHT, "GIP: D-pad right" },
        { 0x09, PAD_HAT_UP | PAD_HAT_RIGHT, "GIP: D-pad up-right (3, as logged)" },
        { 0x06, PAD_HAT_DOWN | PAD_HAT_LEFT, "GIP: D-pad down-left (c, as logged)" },
    };
    for (unsigned k = 0; k < sizeof dpad / sizeof dpad[0]; k++) {
        n = gip_input(p, (uint8_t)(30 + k), 0, dpad[k].b5, 0, 0, 0, 0, 0, 0);
        xbox_report(s, p, n, out);
        check(fed.hat == dpad[k].hat && fed.buttons == 0, dpad[k].what);
    }

    /* triggers 0..1023; sticks at their ends */
    n = gip_input(p, 40, 0, 0, 1023, 512, -32768, 32767, 32767, -32768);
    xbox_report(s, p, n, out);
    check(fed.axis[PAD_AXIS_LT] == 32767, "GIP: left trigger pressed: 32767");
    check(fed.axis[PAD_AXIS_RT] > -100 && fed.axis[PAD_AXIS_RT] < 100,
          "GIP: right trigger half way: about 0");
    check(fed.axis[PAD_AXIS_LX] == -32768 && fed.axis[PAD_AXIS_LY] == -32767 &&
              fed.axis[PAD_AXIS_RX] == 32767 && fed.axis[PAD_AXIS_RY] == 32767,
          "GIP: sticks at their ends (-32768 up turns to 32767 down)");

    /* Share: a Series pad's longer packet, bit 0 of the byte 18 from its end */
    n = gip_input(p, 43, 0, 0, 0, 0, 0, 0, 0, 0);
    p[40 - 18] = 0x01;
    xbox_report(s, p, 40, out);
    check(fed.buttons == PAD_MISC, "GIP: Share (40 bytes, byte 22)");
    p[40 - 18] = 0x00;
    xbox_report(s, p, 40, out);
    check(fed.buttons == 0, "GIP: Share let go");
    p[20] = 0x01;
    xbox_report(s, p, 40, out);
    check(fed.buttons == 0, "GIP: other bytes past 18 are no button");
    p[20] = 0x00;

    /* the Xbox button: its own packet, which asks for an ack */
    static const uint8_t guide_down[] = { 0x07, 0x30, 0x05, 0x02, 0x01, 0x5b };
    static const uint8_t guide_up[] = { 0x07, 0x30, 0x06, 0x02, 0x00, 0x5b };
    static const uint8_t ack5[] = { 0x01, 0x20, 0x05, 0x09, 0x00, 0x07, 0x20, 0x02,
                                    0x00, 0x00, 0x00, 0x00, 0x00 };
    int a = xbox_report(s, guide_down, 6, out);
    check(a == 13 && same(out, ack5, 13), "GIP: Xbox button: acknowledged (01 20 05 09 00 07 20 02 ...)");
    check(fed.buttons == PAD_GUIDE, "GIP: Xbox button down");
    n = gip_input(p, 41, 0x10, 0, 0, 0, 0, 0, 0, 0);
    xbox_report(s, p, n, out);
    check(fed.buttons == (PAD_GUIDE | PAD_A), "GIP: held through an input packet (A too)");
    xbox_report(s, guide_up, 6, out);
    check(fed.buttons == PAD_A, "GIP: Xbox button up");

    /* a packet too short for its kind is not taken */
    feeds = 0;
    n = gip_input(p, 42, 0x20, 0, 0, 0, 0, 0, 0, 0);
    xbox_report(s, p, 10, out);
    check(feeds == 0, "GIP: a cut-short input packet is dropped");
    check(xbox_report(s, p, 3, out) == 0 && feeds == 0, "GIP: under 4 bytes: nothing");

    /* rumble: all motors, strength /512, 255 x 10 ms on, repeated */
    int r = xbox_rumble(s, 65535, 32768, out);
    static const uint8_t rumble[] = { 0x09, 0x00, 0x03, 0x09, 0x00, 0x0f, 0x00, 0x00,
                                      127, 64, 0xff, 0x00, 0xff };
    check(r == 13 && same(out, rumble, 13), "GIP: rumble 09 00 03 09 00 0f 00 00 7f 40 ff 00 ff");
    r = xbox_rumble(s, 0, 0, out);
    check(r == 13 && out[2] == 0x04 && out[8] == 0 && out[9] == 0, "GIP: rumble off, next sequence");

    xbox_detach(s);
    check(detached == 1, "GIP: detached");
    check(xbox_report(s, p, n, out) == 0 && xbox_rumble(s, 1, 1, out) == 0,
          "GIP: a detached slot does nothing");
}

/* A One pad that is not a Series one: no Share. */
static void check_one(void)
{
    uint8_t p[64], out[64];
    int s = xbox_attach(XBOX_ONE, "port 5", "Controller", 0x045e, 0x02ea);
    check(attached_info.nbuttons == 11, "GIP: an Xbox One S pad: 11 buttons");
    gip_input(p, 1, 0, 0, 0, 0, 0, 0, 0, 0);
    p[22] = 0x01;
    xbox_report(s, p, 40, out);
    check(fed.buttons == 0 && fed.nbuttons == 11, "GIP: no Share on it");
    xbox_detach(s);
}

static void check_360(void)
{
    uint8_t p[64], out[64];
    int s = xbox_attach(XBOX_360, "port 4", "Controller", 0x045e, 0x028e);
    check(s >= 0 && attached_info.type == PAD_TYPE_XBOX360, "XInput: a slot, type Xbox 360");
    static const uint8_t ring[] = { 0x01, 0x03, 0x06 };
    check(xbox_init_packet(s, 0, out) == 3 && same(out, ring, 3), "XInput: the ring, player 1 (01 03 06)");
    check(xbox_init_packet(s, 1, out) == 0, "XInput: one wake-up packet");

    static const struct { uint8_t b2, b3; uint32_t want; uint8_t hat; const char *what; } btn[] = {
        { 0, 0x10, PAD_A, 0, "XInput: A" },        { 0, 0x20, PAD_B, 0, "XInput: B" },
        { 0, 0x40, PAD_X, 0, "XInput: X" },        { 0, 0x80, PAD_Y, 0, "XInput: Y" },
        { 0, 0x01, PAD_LB, 0, "XInput: LB" },      { 0, 0x02, PAD_RB, 0, "XInput: RB" },
        { 0, 0x04, PAD_GUIDE, 0, "XInput: Guide" },
        { 0x20, 0, PAD_BACK, 0, "XInput: Back" },  { 0x10, 0, PAD_START, 0, "XInput: Start" },
        { 0x40, 0, PAD_LSTICK, 0, "XInput: left stick in" },
        { 0x80, 0, PAD_RSTICK, 0, "XInput: right stick in" },
        { 0x01, 0, 0, PAD_HAT_UP, "XInput: D-pad up" },
        { 0x02, 0, 0, PAD_HAT_DOWN, "XInput: D-pad down" },
        { 0x04, 0, 0, PAD_HAT_LEFT, "XInput: D-pad left" },
        { 0x08, 0, 0, PAD_HAT_RIGHT, "XInput: D-pad right" },
    };
    for (unsigned k = 0; k < sizeof btn / sizeof btn[0]; k++) {
        int n = x360_input(p, btn[k].b2, btn[k].b3, 0, 0, 0, 0, 0, 0);
        check(xbox_report(s, p, n, out) == 0 && fed.buttons == btn[k].want &&
                  fed.hat == btn[k].hat,
              btn[k].what);
    }
    int n = x360_input(p, 0, 0, 255, 0, 1000, 2000, -3000, -32768);
    xbox_report(s, p, n, out);
    check(fed.axis[PAD_AXIS_LT] == 32767 && fed.axis[PAD_AXIS_RT] == -32768,
          "XInput: triggers 0..255");
    check(fed.axis[PAD_AXIS_LX] == 1000 && fed.axis[PAD_AXIS_LY] == -2000 &&
              fed.axis[PAD_AXIS_RX] == -3000 && fed.axis[PAD_AXIS_RY] == 32767,
          "XInput: sticks (Y turned down)");

    feeds = 0;
    static const uint8_t ledstatus[] = { 0x01, 0x03, 0x06 };
    check(xbox_report(s, ledstatus, 3, out) == 0 && feeds == 0, "XInput: an LED report is no state");
    static const uint8_t rumble[] = { 0x00, 0x08, 0x00, 0xff, 0x80, 0x00, 0x00, 0x00 };
    check(xbox_rumble(s, 65535, 32768, out) == 8 && same(out, rumble, 8),
          "XInput: rumble 00 08 00 ff 80 00 00 00");
    xbox_detach(s);
}

int main(void)
{
    check_gip();
    check_one();
    check_360();
    printf("xbox-check: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed", checks,
           failures);
    return failures ? 1 : 0;
}
