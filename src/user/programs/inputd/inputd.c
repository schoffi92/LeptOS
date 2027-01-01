/*
 * inputd - the input service: one "input" for every keyboard and mouse.
 *
 * Input drivers (ps2; later the USB keyboard and mouse) find no clients of
 * their own: they feed inputd raw events with calls (rat/input.h), and
 * inputd passes them to its one listener, the display server, as INPUT_KEY
 * and INPUT_MOUSE messages. Only root may feed it: a user program cannot
 * type into another's window. And only root may listen, one process at a
 * time: the keys include passwords.
 *
 * What it does with keys, so that every keyboard behaves the same:
 *   - the modifiers (Shift, Ctrl, Alt, AltGr, Super) and Caps Lock, held
 *     on any keyboard, come with every key;
 *   - a first US translation (ascii, ch), which the display server redoes
 *     with the session's layout;
 *   - key repeat: a held key (not a modifier) comes again after
 *     INPUT_REPEAT_DELAY_MS, then every INPUT_REPEAT_MS, until released or
 *     another key is pressed. A PS/2 keyboard repeats by itself and a USB
 *     one does not, so a press of a key that is already down is dropped
 *     and inputd makes the repeats for both.
 *
 * And the pads (game pads, joysticks): pads.c, rat/pad.h.
 */

#include "rat.h"
#include <rat/input.h>
#include <rat/pad.h>
#include "pads.h"

#define SC_LEFT_SHIFT  0x2A
#define SC_RIGHT_SHIFT 0x36
#define SC_CTRL        0x1D     /* right Ctrl: E0 1D */
#define SC_ALT         0x38     /* right Alt (AltGr): E0 38 */
#define SC_CAPS_LOCK   0x3A
#define SC_GUI_L       0x5B     /* E0 5B */
#define SC_GUI_R       0x5C     /* E0 5C */

/* US layout, scancodes 0x00..0x39. 0 = no character (Ctrl, Shift, Alt...). */
static const char normal_map[] = {
    0,   27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,
    'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
    'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
};
static const char shifted_map[] = {
    0,   27,  '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,
    'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
    'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ',
};
_Static_assert(sizeof(normal_map) == 0x3A && sizeof(shifted_map) == 0x3A,
               "keymaps must cover scancodes 0x00..0x39");

static uint64_t listener;               /* a pid; 0: none */

static void publish(uint64_t type, const void *event, size_t size)
{
    struct rat_message msg = { .type = type };
    memcpy(msg.data, event, size);
    if (listener && sys_send(listener, &msg) == RAT_ENOPROC)
        listener = 0;                   /* (a full mailbox drops the event) */
}

/* INPUT_LISTEN from a root process. */
static int64_t listen(uint64_t pid)
{
    if (listener && sys_sigsend((int64_t)listener, 0) != RAT_ENOPROC)
        return RAT_EBUSY;
    listener = pid;
    return 0;
}

/* ---- keys ---- */

/* Which keys are down: [extended][scancode]. */
static uint8_t down[2][128];
static int caps_lock;

static uint8_t modifiers(void)
{
    int shift = down[0][SC_LEFT_SHIFT] || down[0][SC_RIGHT_SHIFT];
    return (uint8_t)((shift ? INPUT_MOD_SHIFT : 0) |
                     (down[0][SC_CTRL] || down[1][SC_CTRL] ? INPUT_MOD_CTRL : 0) |
                     (down[0][SC_ALT] || down[1][SC_ALT] ? INPUT_MOD_ALT : 0) |
                     (down[1][SC_ALT] ? INPUT_MOD_ALTGR : 0) |
                     (caps_lock ? INPUT_MOD_CAPS : 0) |
                     (down[1][SC_GUI_L] || down[1][SC_GUI_R] ? INPUT_MOD_SUPER : 0));
}

static int is_modifier(uint8_t code, int extended)
{
    if (extended)
        return code == SC_CTRL || code == SC_ALT || code == SC_GUI_L || code == SC_GUI_R;
    return code == SC_LEFT_SHIFT || code == SC_RIGHT_SHIFT || code == SC_CTRL ||
           code == SC_ALT || code == SC_CAPS_LOCK;
}

static char translate(uint8_t code)
{
    if (code >= sizeof(normal_map))
        return 0;
    int shift = down[0][SC_LEFT_SHIFT] || down[0][SC_RIGHT_SHIFT];
    char c = shift ? shifted_map[code] : normal_map[code];
    /* Caps Lock only affects letters, and Shift reverses it. */
    if (caps_lock && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
        c = shift ? normal_map[code] : shifted_map[code];
    return c;
}

static void send_key(uint8_t code, int extended, int pressed)
{
    struct input_key ev = { .scancode = code, .pressed = (uint8_t)pressed,
                            .extended = (uint8_t)extended };
    if (!extended) {
        ev.ascii = translate(code);
        ev.ch = (unsigned char)ev.ascii;    /* US; the display server re-translates */
    }
    ev.modifiers = modifiers();
    publish(INPUT_KEY, &ev, sizeof(ev));
}

/* The key that repeats (if any), and when it comes next (sys_clock ns). */
static int repeat_on;
static uint8_t repeat_code, repeat_ext;
static int64_t repeat_at;

static void key(uint8_t code, int extended, int pressed)
{
    code &= 0x7F;
    extended = extended ? 1 : 0;
    if (pressed && down[extended][code])
        return;                         /* the keyboard's own repeat */
    if (!pressed && !down[extended][code])
        return;                         /* a release we never saw pressed */
    down[extended][code] = (uint8_t)pressed;

    if (!extended && code == SC_CAPS_LOCK) {
        if (pressed)
            caps_lock = !caps_lock;
        return;                         /* as before: Caps Lock is not an event */
    }
    send_key(code, extended, pressed);

    if (is_modifier(code, extended))
        return;                         /* modifiers neither repeat nor stop one */
    if (pressed) {
        repeat_on = 1;
        repeat_code = code;
        repeat_ext = (uint8_t)extended;
        repeat_at = sys_clock() + (int64_t)INPUT_REPEAT_DELAY_MS * 1000000;
    } else if (repeat_on && code == repeat_code && extended == repeat_ext) {
        repeat_on = 0;
    }
}

/* Repeat the held key if it is time; how long until the next (ms, 0: none). */
static uint64_t repeat_tick(void)
{
    if (!repeat_on)
        return 0;
    int64_t now = sys_clock();
    if (now >= repeat_at) {
        send_key(repeat_code, repeat_ext, 1);
        repeat_at += (int64_t)INPUT_REPEAT_MS * 1000000;
        if (repeat_at < now)            /* we were late: do not catch up */
            repeat_at = now + (int64_t)INPUT_REPEAT_MS * 1000000;
    }
    int64_t wait = (repeat_at - now) / 1000000;
    return wait < 1 ? 1 : (uint64_t)wait;
}

/* ---- the service ---- */

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;
    if (sys_register("input") < 0) {
        print("inputd: cannot register the name 'input'\n");
        return 1;
    }
    print("inputd: ready\n");

    for (;;) {
        static union {
            uint32_t op;
            struct input_feed feed;
            struct pad_attach attach;
            struct pad_feed pad_feed;
            struct pad_rumble rumble;
            struct pad_config config;
        } req;
        struct input_feed feed;
        uint64_t len;
        uint32_t uid, gid;
        uint64_t wait = repeat_tick(), pad_wait = pads_tick();
        if (pad_wait && (!wait || pad_wait < wait))
            wait = pad_wait;
        int64_t client = sys_accept_timeout(&req, sizeof req, &len, 1, &uid, &gid, wait);
        if (client == RAT_EMSG) {
            struct rat_message msg;     /* none mean anything here: a */
            sys_receive(&msg);          /* message does not say whose it is */
            continue;
        }
        if (client < 0)
            continue;                   /* the time-out: repeat_tick does it */
        if (len >= sizeof req.op && req.op >= PAD_ATTACH && req.op <= PAD_RAWSTATE) {
            pads_call((uint64_t)client, uid, &req, len > sizeof req ? sizeof req : len);
            continue;
        }
        memcpy(&feed, &req.feed, sizeof feed);

        int64_t status = 0;
        if (uid != RAT_ROOT_UID)
            status = RAT_EPERM;
        else if (len < sizeof feed)
            status = RAT_EINVAL;
        else if (feed.kind == INPUT_FEED_KEY)
            key(feed.scancode, feed.extended, feed.pressed);
        else if (feed.kind == INPUT_FEED_MOUSE)
            publish(INPUT_MOUSE, &feed.mouse, sizeof feed.mouse);
        else if (feed.kind == INPUT_LISTEN)
            status = listen((uint64_t)client);
        else
            status = RAT_EINVAL;
        sys_reply((uint64_t)client, &status, sizeof status);
    }
}
