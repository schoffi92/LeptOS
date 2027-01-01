#pragma once

#include <stdint.h>
#include <rat/display.h>

/*
 * The display hardware, as the rest of the display server sees it: a
 * screen of width x height XRGB pixels that rectangles are copied to.
 *
 * A backend is one kind of hardware. The kernel hands over the boot
 * framebuffer and the graphics card it found (rat/display.h); gpu_init
 * asks each backend in turn whether the card is its own, and the first
 * that says yes and starts drives the screen. The last one, fb, takes any
 * machine: it only writes the framebuffer GRUB set up.
 *
 *   fb.c     the boot framebuffer (VBE or GOP): one mode, no cursor
 *   svga.c   VMware SVGA II, VirtualBox's VMSVGA: modes, hardware cursor
 *   intel.c  Intel display 12/13 (Tiger Lake .. Raptor Lake): builds on
 *            what the firmware set up; modes by the pipe scaler, the
 *            cursor plane if the firmware gave it a display buffer
 *
 * A backend fills only what its hardware can do; a NULL hook means "no":
 * modes == NULL is one fixed mode, cursor_image == NULL a cursor the
 * display server draws itself.
 */

struct gpu_mode {
    uint16_t width, height;
};

struct gpu_backend {
    const char *name;

    /* 1 if this backend drives the card (or screen) b describes. */
    int (*probe)(const struct display_boot *b);
    /* Take over the hardware, at the boot framebuffer's size if it can.
       0 = ok; anything else and the next backend is asked. */
    int (*init)(const struct display_boot *b);

    uint32_t (*width)(void);
    uint32_t (*height)(void);

    /* The modes it can set, into out[0..max); returns how many. */
    int (*modes)(struct gpu_mode *out, int max);
    /* Switch to w x h. 0 = done; otherwise the old mode stays. */
    int (*set_mode)(uint32_t w, uint32_t h);

    /* Copy the rectangle (x, y, w, h) of `image` (a whole screen of pixels,
       `stride` pixels per line) to the same place on the screen. */
    void (*present)(const uint32_t *image, uint32_t stride, int x, int y, int w, int h);

    /* A hardware cursor: its picture (w x h ARGB, hot spot hx, hy), then
       its position. cursor_image returns 0 if the hardware took it. */
    int (*cursor_image)(const uint32_t *argb, int w, int h, int hx, int hy);
    void (*cursor_move)(int x, int y, int visible);
};

/* Copy n pixels: one rep movsd, much faster than rat.c's byte memcpy. */
static inline void gpu_copy_pixels(uint32_t *dst, const uint32_t *src, uint64_t n)
{
    __asm__ volatile("rep movsl" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
}

extern const struct gpu_backend gpu_svga, gpu_intel, gpu_fb;

/* The backend driving the screen (set by gpu_init). */
extern const struct gpu_backend *gpu;

/* Find and start the backend for the kernel's arguments; 0 = ok. */
int gpu_init(uint64_t arg0, uint64_t arg1);
