/*
 * The fb backend: the linear framebuffer GRUB set up through VBE or GOP,
 * mapped into this process by the kernel. It works on any machine GRUB
 * found a 32-bit framebuffer on, so it is the last backend gpu_init asks.
 *
 * Only ever written, never read: on real hardware framebuffer memory is
 * fast to write but very slow to read back. The picture is composed in
 * ordinary memory (the back buffer) and copied here.
 */

#include "gpu.h"

static uint32_t *screen;
static uint32_t width, height, pitch_pixels;

static int fb_probe(const struct display_boot *b)
{
    return b->fb_addr != 0;
}

static int fb_init(const struct display_boot *b)
{
    if (b->fb_width == 0 || b->fb_height == 0 || b->fb_pitch < b->fb_width * 4 || b->fb_pitch % 4)
        return -1;
    screen = (uint32_t *)b->fb_addr;
    width = b->fb_width;
    height = b->fb_height;
    pitch_pixels = b->fb_pitch / 4;
    return 0;
}

static uint32_t fb_width(void)
{
    return width;
}

static uint32_t fb_height(void)
{
    return height;
}

static void fb_present(const uint32_t *image, uint32_t stride, int x, int y, int w, int h)
{
    for (int row = 0; row < h; row++)
        gpu_copy_pixels(screen + (uint64_t)(y + row) * pitch_pixels + x,
                        image + (uint64_t)(y + row) * stride + x, (uint64_t)w);
}

const struct gpu_backend gpu_fb = {
    .name = "fb",
    .probe = fb_probe,
    .init = fb_init,
    .width = fb_width,
    .height = fb_height,
    .present = fb_present,
};
