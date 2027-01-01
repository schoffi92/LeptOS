#pragma once

/*
 * The simulator's screen: simscreen (the PC window, keyboard and mouse) and
 * the display server's "sim" backend (display/gpu_sim.c).
 *
 * To the display server, simscreen is a graphics card: the backend asks
 * how big the screen is (SIMSCREEN_INFO), makes a framebuffer in shared
 * memory, grants it to simscreen (which writes only the header's lock
 * and flags) and hands it over
 * (SIMSCREEN_ATTACH); a new screen mode is a new framebuffer. After
 * drawing, it notes the changed rectangle in the framebuffer's header and,
 * if simscreen is not already told, sends it SIMSCREEN_DAMAGE.
 *
 * To the rest of LeptOS, simscreen is the hardware around the display:
 * keys and mouse buttons go to inputd as a driver's feed (rat/input.h),
 * the pointer's place to the display server as WIN_POINTER, as VirtualBox's
 * mouse integration does (vmmdevd). Closing the window turns the
 * simulated machine off.
 */

#include <stdint.h>

#define SIMSCREEN_NAME "simscreen"

enum {
    SIMSCREEN_INFO = 1,         /* -> width, height: the screen to start with */
    SIMSCREEN_ATTACH = 2,       /* width, height, shm_id: the framebuffer (root) */
};

struct simscreen_request {
    uint32_t op;
    uint32_t width, height;
    uint32_t reserved;
    uint64_t shm_id;
};

struct simscreen_reply {
    int64_t status;
    uint32_t width, height;
};

#define SIMSCREEN_DAMAGE 0x5301     /* message: the framebuffer changed */

/* For tests: draw the window, read back what SDL drew, count the pixels
   that differ from the framebuffer, and (if $LEPTOS_SIM_CAPTURE names a
   file on the PC) save it as a PNG. The answer, SIMSCREEN_CAPTURED, holds
   the count as an int64_t: -1 if there was nothing to read. */
#define SIMSCREEN_CAPTURE  0x5302
#define SIMSCREEN_CAPTURED 0x5303

/* The framebuffer: this header, then width x height XRGB pixels. */
#define SIMSCREEN_MAGIC 0x4D495353u /* "SSIM" */
#define SIMSCREEN_HEADER 64

struct simscreen_fb {
    uint32_t magic, width, height, stride;  /* stride in pixels */
    uint32_t lock;              /* a spin lock for the rectangle below */
    uint32_t pending;           /* 1: simscreen was told, has not looked yet */
    int32_t x0, y0, x1, y1;     /* changed since simscreen last looked (x1 <= x0: nothing) */
};

_Static_assert(sizeof(struct simscreen_fb) <= SIMSCREEN_HEADER, "header too big");

static inline void simscreen_lock(volatile uint32_t *l)
{
    while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE))
        ;
}

static inline void simscreen_unlock(volatile uint32_t *l)
{
    __atomic_store_n(l, 0, __ATOMIC_RELEASE);
}
