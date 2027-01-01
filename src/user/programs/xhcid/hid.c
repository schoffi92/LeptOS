/*
 * hid.c - USB keyboards and mice in the HID boot protocol, fed to inputd.
 *
 * In the boot protocol (SET_PROTOCOL 0, which every boot-class keyboard
 * and mouse must accept, so a BIOS can use them without parsing report
 * descriptors) the reports have a fixed layout:
 *
 *   keyboard, 8 bytes: modifiers (a bit each: left Ctrl, Shift, Alt, GUI,
 *     then the right ones), a reserved byte, then up to six keys held now,
 *     as HID usage ids (0: none; 1: too many keys at once, "rollover").
 *   mouse, 3 or more bytes: buttons (bit 0 left, 1 right, 2 middle), then
 *     X and Y movement as signed bytes (Y grows downwards, as on a
 *     screen), and often a wheel byte: HID counts it positive away from
 *     the user, inputd towards (as PS/2 does), so its sign is turned.
 *
 * A keyboard report says what is held, not what changed: the change is the
 * difference from the last report. inputd takes PC set-1 scancodes, so
 * each usage is mapped to its set-1 code (with E0 for the keys the PC/AT
 * keyboard added later); inputd and the display server then treat a USB
 * key exactly like a PS/2 one: layouts, AltGr, shortcuts and repeat.
 */

#include "rat.h"
#include <rat/input.h>
#include "hid.h"

#define E0 0x100

/* HID usage (page 7) -> set-1 scancode (| E0), from 0x04 (A) on. 0: none. */
static const uint16_t usage_map[] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26,   /* a-l */
    0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C, /* m-z */
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,                         /* 1-0 */
    0x1C, 0x01, 0x0E, 0x0F, 0x39,               /* Enter Esc Backspace Tab Space */
    0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B,         /* - = [ ] \ and the non-US # */
    0x27, 0x28, 0x29, 0x33, 0x34, 0x35, 0x3A,   /* ; ' ` , . / CapsLock */
    0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,  /* F1-F12 */
    E0 | 0x37, 0x46, 0,                         /* PrintScreen ScrollLock Pause */
    E0 | 0x52, E0 | 0x47, E0 | 0x49,            /* Insert Home PageUp */
    E0 | 0x53, E0 | 0x4F, E0 | 0x51,            /* Delete End PageDown */
    E0 | 0x4D, E0 | 0x4B, E0 | 0x50, E0 | 0x48, /* Right Left Down Up */
    0x45, E0 | 0x35, 0x37, 0x4A, 0x4E, E0 | 0x1C,   /* NumLock, keypad / * - + Enter */
    0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,  /* keypad 1-9 0 . */
    0x56, E0 | 0x5D,                            /* the non-US \ (ISO), Menu */
};

/* The modifier bits of byte 0, in order. */
static const uint16_t modifier_map[8] = {
    0x1D, 0x2A, 0x38, E0 | 0x5B,                /* left Ctrl Shift Alt GUI */
    E0 | 0x1D, 0x36, E0 | 0x38, E0 | 0x5C,      /* right Ctrl Shift Alt(Gr) GUI */
};

#define USAGE_CAPS_LOCK 0x39

static int64_t input = -1;

static void feed(struct input_feed *f)
{
    if (input < 0)
        input = sys_lookup("input");
    if (input < 0)
        return;                         /* no input service (yet): dropped */
    int64_t status;
    if (sys_call((uint64_t)input, f, sizeof *f, &status, sizeof status) < 0)
        input = -1;                     /* look it up again next time */
}

static void key(uint16_t code, int pressed)
{
    if (!code)
        return;
    struct input_feed f = { .kind = INPUT_FEED_KEY, .scancode = (uint8_t)code,
                            .extended = (code & E0) ? 1 : 0, .pressed = (uint8_t)pressed };
    feed(&f);
}

static uint16_t usage_code(uint8_t usage)
{
    return usage < sizeof usage_map / sizeof usage_map[0] ? usage_map[usage] : 0;
}

static int holds(const uint8_t *r, uint8_t usage)
{
    for (int i = 2; i < 8; i++)
        if (r[i] == usage)
            return 1;
    return 0;
}

int hid_keyboard(struct hid_keyboard *k, const uint8_t *r, int len)
{
    if (len < 8)
        return 0;
    for (int i = 2; i < 8; i++)
        if (r[i] == 1)
            return 0;                   /* rollover: the report says nothing */
    int caps = 0;

    /* Releases first, then presses: a quick a-then-b keeps its order. */
    uint8_t changed = (uint8_t)(k->last[0] ^ r[0]);
    for (int b = 0; b < 8; b++)
        if ((changed >> b & 1) && !(r[0] >> b & 1))
            key(modifier_map[b], 0);
    for (int i = 2; i < 8; i++)
        if (k->last[i] > 1 && !holds(r, k->last[i]))
            key(usage_code(k->last[i]), 0);
    for (int b = 0; b < 8; b++)
        if ((changed >> b & 1) && (r[0] >> b & 1))
            key(modifier_map[b], 1);
    for (int i = 2; i < 8; i++)
        if (r[i] > 1 && !holds(k->last, r[i])) {
            key(usage_code(r[i]), 1);
            if (r[i] == USAGE_CAPS_LOCK)
                caps = 1;
        }
    memcpy(k->last, r, 8);
    return caps;
}

void hid_mouse(const uint8_t *r, int len)
{
    if (len < 3)
        return;
    struct input_feed f = {
        .kind = INPUT_FEED_MOUSE,
        .mouse = { .dx = (int8_t)r[1], .dy = (int8_t)r[2], .buttons = r[0] & 0x07,
                   .wheel = len >= 4 ? (int8_t)-(int8_t)r[3] : 0 },
    };
    feed(&f);
}
