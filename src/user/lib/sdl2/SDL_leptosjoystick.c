/*
 * SDL_leptosjoystick.c - SDL's joysticks and game controllers on LeptOS:
 * the pads of inputd's pad service (rat/pad.h).
 *
 * Like our video and audio drivers, it fills one of SDL's fixed places:
 * SDL_JOYSTICK_DUMMY, whose driver (SDL_DUMMY_JoystickDriver) is this one;
 * SDL's own dummy joystick is not built (mk/sdl2.mk).
 *
 * It asks rather than listens: each SDL update reads the state of every
 * open pad (PAD_STATE), and twice a second the list (PAD_LIST) for pads
 * that came or went. Watching (PAD_WATCH) would bring messages to the
 * program's mailbox, where the display server's window events arrive too
 * and the video driver takes whatever comes.
 *
 * A pad in the standard layout (Xbox, PlayStation, a mapped one) is a game
 * controller at once: GetGamepadMapping gives SDL its mapping, which is
 * the standard order itself (a:b0 b:b1 ... misc1:b11, leftx:a0 ... the
 * triggers a4 a5, the D-pad the hat). Other pads are joysticks, which an
 * SDL_GameControllerAddMapping line can make controllers.
 *
 * Rumble: SDL times it (it calls Rumble with 0, 0 when the time is up);
 * we ask inputd for the longest it allows, which also stops it if the
 * program is gone.
 */

#include "SDL_internal.h"

#include "SDL_events.h"
#include "SDL_joystick.h"
#include "SDL_timer.h"
#include "joystick/SDL_sysjoystick.h"
#include "joystick/SDL_joystick_c.h"

#include "rat.h"
#include <rat/pad.h>

#define LIST_EVERY_MS 500

struct pad_dev {
    int used;
    struct pad_info info;
    SDL_JoystickID instance;
};

struct joystick_hwdata {
    int id;                         /* inputd's */
    uint32_t serial;
    struct pad_raw last;
    int have;
};

static struct pad_dev devs[PADS_MAX];
static int64_t input = -1;
static Uint32 listed_at;
static int ever_listed;

static int64_t call(const void *req, size_t len, void *reply, size_t rlen)
{
    if (input < 0)
        input = sys_lookup("input");
    if (input < 0)
        return RAT_ENOENT;
    int64_t n = sys_call((uint64_t)input, req, len, reply, rlen);
    if (n < (int64_t)sizeof(int64_t)) {
        input = -1;
        return RAT_ENOENT;
    }
    return *(int64_t *)reply;
}

/* The device_index-th pad we know (SDL numbers them 0..count-1). */
static struct pad_dev *nth(int device_index)
{
    for (int i = 0; i < PADS_MAX; i++)
        if (devs[i].used && device_index-- == 0)
            return &devs[i];
    return NULL;
}

/* Compare with inputd's list: pads gone, pads new. */
static void relist(void)
{
    static struct pad_list l;
    struct pad_request rq = { .op = PAD_LIST };
    if (call(&rq, sizeof rq, &l, sizeof l) < 0)
        l.n = 0;                        /* no service, or not ours to read */
    for (int i = 0; i < PADS_MAX; i++) {
        if (!devs[i].used)
            continue;
        int still = 0;
        for (uint32_t k = 0; k < l.n && k < PADS_MAX; k++)
            if (l.pad[k].id == devs[i].info.id && l.pad[k].serial == devs[i].info.serial)
                still = 1;
        if (!still) {
            devs[i].used = 0;
            SDL_PrivateJoystickRemoved(devs[i].instance);
        }
    }
    for (uint32_t k = 0; k < l.n && k < PADS_MAX; k++) {
        int known = 0, free_at = -1;
        for (int i = 0; i < PADS_MAX; i++) {
            if (devs[i].used && devs[i].info.id == l.pad[k].id &&
                devs[i].info.serial == l.pad[k].serial)
                known = 1;
            if (!devs[i].used && free_at < 0)
                free_at = i;
        }
        if (known || free_at < 0)
            continue;
        devs[free_at].used = 1;
        devs[free_at].info = l.pad[k];
        devs[free_at].info.name[PAD_NAME_MAX - 1] = '\0';
        devs[free_at].instance = SDL_GetNextJoystickInstanceID();
        SDL_PrivateJoystickAdded(devs[free_at].instance);
    }
}

static int LEPTOS_JoystickInit(void)
{
    SDL_zeroa(devs);
    relist();
    listed_at = SDL_GetTicks();
    ever_listed = 1;
    return 0;
}

static int LEPTOS_JoystickGetCount(void)
{
    int n = 0;
    for (int i = 0; i < PADS_MAX; i++)
        n += devs[i].used;
    return n;
}

static void LEPTOS_JoystickDetect(void)
{
    Uint32 now = SDL_GetTicks();
    if (!ever_listed || SDL_TICKS_PASSED(now, listed_at + LIST_EVERY_MS)) {
        relist();
        listed_at = now;
        ever_listed = 1;
    }
}

static const char *LEPTOS_JoystickGetDeviceName(int device_index)
{
    struct pad_dev *d = nth(device_index);
    return d ? d->info.name : NULL;
}

static const char *LEPTOS_JoystickGetDevicePath(int device_index)
{
    return NULL;
}

static int LEPTOS_JoystickGetDeviceSteamVirtualGamepadSlot(int device_index)
{
    return -1;
}

static int LEPTOS_JoystickGetDevicePlayerIndex(int device_index)
{
    return -1;
}

static void LEPTOS_JoystickSetDevicePlayerIndex(int device_index, int player_index)
{
}

static SDL_JoystickGUID LEPTOS_JoystickGetDeviceGUID(int device_index)
{
    struct pad_dev *d = nth(device_index);
    SDL_JoystickGUID guid;
    SDL_zero(guid);
    if (d)
        guid = SDL_CreateJoystickGUID(SDL_HARDWARE_BUS_USB, d->info.vendor, d->info.product, 0,
                                      NULL, d->info.name, 'L', d->info.type);
    return guid;
}

static SDL_JoystickID LEPTOS_JoystickGetDeviceInstanceID(int device_index)
{
    struct pad_dev *d = nth(device_index);
    return d ? d->instance : -1;
}

static int LEPTOS_JoystickOpen(SDL_Joystick *joystick, int device_index)
{
    struct pad_dev *d = nth(device_index);
    if (!d)
        return SDL_SetError("No such pad");
    struct joystick_hwdata *h = SDL_calloc(1, sizeof *h);
    if (!h)
        return SDL_OutOfMemory();
    h->id = d->info.id;
    h->serial = d->info.serial;
    joystick->hwdata = h;
    joystick->nbuttons = d->info.nbuttons;
    joystick->naxes = d->info.naxes;
    joystick->nhats = (d->info.flags & PAD_F_HAT) ? 1 : 0;
    return 0;
}

static int LEPTOS_JoystickRumble(SDL_Joystick *joystick, Uint16 low, Uint16 high)
{
    struct joystick_hwdata *h = joystick->hwdata;
    struct pad_rumble rq = { .op = PAD_RUMBLE, .id = (uint32_t)h->id, .strong = low,
                             .weak = high, .ms = 10000 };
    struct pad_reply r;
    if (call(&rq, sizeof rq, &r, sizeof r) < 0)
        return SDL_Unsupported();
    return 0;
}

static int LEPTOS_JoystickRumbleTriggers(SDL_Joystick *joystick, Uint16 left, Uint16 right)
{
    return SDL_Unsupported();
}

static Uint32 LEPTOS_JoystickGetCapabilities(SDL_Joystick *joystick)
{
    struct joystick_hwdata *h = joystick->hwdata;
    for (int i = 0; i < PADS_MAX; i++)
        if (devs[i].used && devs[i].info.id == h->id && devs[i].info.serial == h->serial)
            return (devs[i].info.flags & PAD_F_RUMBLE) ? SDL_JOYCAP_RUMBLE : 0;
    return 0;
}

static int LEPTOS_JoystickSetLED(SDL_Joystick *joystick, Uint8 red, Uint8 green, Uint8 blue)
{
    return SDL_Unsupported();
}

static int LEPTOS_JoystickSendEffect(SDL_Joystick *joystick, const void *data, int size)
{
    return SDL_Unsupported();
}

static int LEPTOS_JoystickSetSensorsEnabled(SDL_Joystick *joystick, SDL_bool enabled)
{
    return SDL_Unsupported();
}

static void LEPTOS_JoystickUpdate(SDL_Joystick *joystick)
{
    struct joystick_hwdata *h = joystick->hwdata;
    struct pad_request rq = { .op = PAD_STATE, .id = (uint32_t)h->id };
    struct pad_state s;
    if (call(&rq, sizeof rq, &s, sizeof s) < 0 || s.serial != h->serial)
        return;                         /* gone: relist() tells SDL */
    for (int b = 0; b < joystick->nbuttons && b < PAD_RAW_BUTTONS; b++) {
        Uint8 now = (s.raw.buttons >> b) & 1;
        if (!h->have || now != ((h->last.buttons >> b) & 1))
            SDL_PrivateJoystickButton(joystick, (Uint8)b, now ? SDL_PRESSED : SDL_RELEASED);
    }
    for (int a = 0; a < joystick->naxes && a < PAD_RAW_AXES; a++)
        if (!h->have || s.raw.axis[a] != h->last.axis[a])
            SDL_PrivateJoystickAxis(joystick, (Uint8)a, s.raw.axis[a]);
    if (joystick->nhats && (!h->have || s.raw.hat != h->last.hat))
        SDL_PrivateJoystickHat(joystick, 0, s.raw.hat);   /* SDL_HAT_* are the same bits */
    h->last = s.raw;
    h->have = 1;
}

static void LEPTOS_JoystickClose(SDL_Joystick *joystick)
{
    SDL_free(joystick->hwdata);
    joystick->hwdata = NULL;
}

static void LEPTOS_JoystickQuit(void)
{
    SDL_zeroa(devs);
    ever_listed = 0;
}

static void button(SDL_InputMapping *m, int b)
{
    m->kind = EMappingKind_Button;
    m->target = (Uint8)b;
}

static void axis(SDL_InputMapping *m, int a)
{
    m->kind = EMappingKind_Axis;
    m->target = (Uint8)a;
}

static void hat(SDL_InputMapping *m, int bit)
{
    m->kind = EMappingKind_Hat;
    m->target = (Uint8)(0 << 4 | bit);  /* hat 0 */
}

static SDL_bool LEPTOS_JoystickGetGamepadMapping(int device_index, SDL_GamepadMapping *out)
{
    struct pad_dev *d = nth(device_index);
    if (!d || !(d->info.flags & PAD_F_STANDARD))
        return SDL_FALSE;
    button(&out->a, 0);
    button(&out->b, 1);
    button(&out->x, 2);
    button(&out->y, 3);
    button(&out->leftshoulder, 4);
    button(&out->rightshoulder, 5);
    button(&out->back, 6);
    button(&out->start, 7);
    button(&out->leftstick, 8);
    button(&out->rightstick, 9);
    button(&out->guide, 10);
    if (d->info.nbuttons > 11)
        button(&out->misc1, 11);
    axis(&out->leftx, PAD_AXIS_LX);
    axis(&out->lefty, PAD_AXIS_LY);
    axis(&out->rightx, PAD_AXIS_RX);
    axis(&out->righty, PAD_AXIS_RY);
    axis(&out->lefttrigger, PAD_AXIS_LT);
    axis(&out->righttrigger, PAD_AXIS_RT);
    hat(&out->dpup, PAD_HAT_UP);
    hat(&out->dpright, PAD_HAT_RIGHT);
    hat(&out->dpdown, PAD_HAT_DOWN);
    hat(&out->dpleft, PAD_HAT_LEFT);
    return SDL_TRUE;
}

SDL_JoystickDriver SDL_DUMMY_JoystickDriver = {
    LEPTOS_JoystickInit,
    LEPTOS_JoystickGetCount,
    LEPTOS_JoystickDetect,
    LEPTOS_JoystickGetDeviceName,
    LEPTOS_JoystickGetDevicePath,
    LEPTOS_JoystickGetDeviceSteamVirtualGamepadSlot,
    LEPTOS_JoystickGetDevicePlayerIndex,
    LEPTOS_JoystickSetDevicePlayerIndex,
    LEPTOS_JoystickGetDeviceGUID,
    LEPTOS_JoystickGetDeviceInstanceID,
    LEPTOS_JoystickOpen,
    LEPTOS_JoystickRumble,
    LEPTOS_JoystickRumbleTriggers,
    LEPTOS_JoystickGetCapabilities,
    LEPTOS_JoystickSetLED,
    LEPTOS_JoystickSendEffect,
    LEPTOS_JoystickSetSensorsEnabled,
    LEPTOS_JoystickUpdate,
    LEPTOS_JoystickClose,
    LEPTOS_JoystickQuit,
    LEPTOS_JoystickGetGamepadMapping,
};
