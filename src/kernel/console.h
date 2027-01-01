#pragma once

#include <stddef.h>
#include <stdint.h>
#include "multiboot2.h"

/* The kernel console (console.c). kprintf, panic and console_write are
   declared in kernel.h, as before. */

/* The 16 text colours (the same in text mode and on the framebuffer). */
enum console_color {
    COLOR_BLACK = 0, COLOR_BLUE = 1, COLOR_GREEN = 2, COLOR_CYAN = 3,
    COLOR_RED = 4, COLOR_MAGENTA = 5, COLOR_BROWN = 6, COLOR_LIGHT_GREY = 7,
    COLOR_DARK_GREY = 8, COLOR_LIGHT_BLUE = 9, COLOR_LIGHT_GREEN = 10,
    COLOR_LIGHT_CYAN = 11, COLOR_LIGHT_RED = 12, COLOR_LIGHT_MAGENTA = 13,
    COLOR_YELLOW = 14, COLOR_WHITE = 15,
};

/* Serial port, plus text mode or the framebuffer GRUB set up (mbi may be
   NULL when the boot information cannot be trusted). */
void console_init(const struct mb2_info *mbi);
void console_describe(void);            /* kprintf what the screen is */

void console_set_color(uint8_t fg, uint8_t bg);
void console_clear(void);
void console_status(const char *s);     /* top-right status field */

/* The framebuffer the console draws on, if there is one in the common
   XRGB layout (blue in the low byte, then green, red). */
struct console_fb {
    uint64_t phys;
    uint32_t width, height, pitch;
};
int console_framebuffer(struct console_fb *out);    /* 1 = yes */

/* The display server owns the screen from now on: the console stops
   drawing (serial output and the kernel log go on). */
void console_handover(void);

/* Something is badly wrong (kernel exception, panic): take the screen back
   so the message is seen, whatever the display server drew. */
void console_reclaim(void);

/* The graphics card is a VMware SVGA II with this index port: reclaiming
   the screen turns its SVGA mode off first. */
void console_set_svga(uint16_t index_port);

/* After vmm_init: map a framebuffer the direct map does not reach (above
   4 GiB) and start drawing on it. Nothing to do otherwise. */
void console_map_framebuffer(void);

/* The display server's pid: only it may call SYS_DISPLAY_GEOMETRY. */
void console_set_display(uint64_t pid);

/* SYS_DISPLAY_GEOMETRY: the picture in the boot framebuffer is now
   width x height, pitch bytes apart; a panic is drawn so. 0, RAT_EPERM
   (not the display server), RAT_EINVAL (it would not fit the framebuffer). */
int64_t console_set_geometry(uint64_t caller, uint32_t width, uint32_t height, uint32_t pitch);
