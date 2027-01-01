/*
 * The display server's backend in the simulator (gpu.h): the "graphics
 * card" is simscreen, a window on the PC (simscreen.h). Built in place of
 * gpu.c, fb.c, svga.c and intel.c; display.c itself is unchanged.
 *
 * The framebuffer is shared memory simscreen maps too. present()
 * copies the changed rectangle into it, as fb.c copies into the boot
 * framebuffer, and tells simscreen when it has not been told already.
 */

#include "gpu.h"
#include "rat.h"
#include "simscreen.h"

const struct gpu_backend *gpu;

static int64_t screen_pid = -1;
static struct simscreen_fb *fb;
static uint32_t *pixels;
static uint64_t fb_address;
static uint32_t width, height;

/* A framebuffer of w x h for simscreen; the old one goes once it has the new. */
static int attach(uint32_t w, uint32_t h)
{
    struct rat_shm shm;
    if (sys_shm_create(SIMSCREEN_HEADER + (uint64_t)w * h * 4, &shm) != 0)
        return -1;
    struct simscreen_fb *nfb = (struct simscreen_fb *)shm.address;
    nfb->magic = SIMSCREEN_MAGIC;
    nfb->width = w;
    nfb->height = h;
    nfb->stride = w;
    nfb->x0 = nfb->y0 = 0;
    nfb->x1 = (int32_t)w;               /* all of it, the first time */
    nfb->y1 = (int32_t)h;
    struct simscreen_request rq = { .op = SIMSCREEN_ATTACH, .width = w, .height = h,
                                    .shm_id = shm.id };
    struct simscreen_reply rp = { .status = RAT_EIO };
    if (sys_shm_grant(shm.id, (uint64_t)screen_pid, 0) != 0 ||
        sys_call((uint64_t)screen_pid, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status != 0) {
        sys_shm_unmap(shm.address);
        return -1;
    }
    if (fb_address)
        sys_shm_unmap(fb_address);
    fb = nfb;
    fb_address = shm.address;
    pixels = (uint32_t *)(shm.address + SIMSCREEN_HEADER);
    width = w;
    height = h;
    return 0;
}

static int sim_probe(const struct display_boot *b)
{
    (void)b;
    return 1;
}

static int sim_init(const struct display_boot *b)
{
    (void)b;
    for (int i = 0; i < 500 && screen_pid < 0; i++) {     /* 5 s for simscreen */
        screen_pid = sys_lookup(SIMSCREEN_NAME);
        if (screen_pid < 0)
            sys_sleep(10);
    }
    struct simscreen_request rq = { .op = SIMSCREEN_INFO };
    struct simscreen_reply rp = { .status = RAT_EIO };
    if (screen_pid < 0 || sys_call((uint64_t)screen_pid, &rq, sizeof rq, &rp, sizeof rp) < 0 ||
        rp.status != 0)
        return -1;
    return attach(rp.width, rp.height);
}

static uint32_t sim_width(void)
{
    return width;
}

static uint32_t sim_height(void)
{
    return height;
}

/* What a PC monitor offers; simscreen's window takes any of them. */
static const struct gpu_mode mode_list[] = {
    { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1280, 1024 },
    { 1366, 768 }, { 1440, 900 }, { 1600, 900 }, { 1680, 1050 }, { 1920, 1080 },
};

static int sim_modes(struct gpu_mode *out, int max)
{
    int n = 0;
    for (unsigned i = 0; i < sizeof mode_list / sizeof mode_list[0] && n < max; i++)
        out[n++] = mode_list[i];
    return n;
}

static int sim_set_mode(uint32_t w, uint32_t h)
{
    return attach(w, h);
}

static void sim_present(const uint32_t *image, uint32_t stride, int x, int y, int w, int h)
{
    for (int row = 0; row < h; row++)
        gpu_copy_pixels(pixels + (uint64_t)(y + row) * width + x,
                        image + (uint64_t)(y + row) * stride + x, (uint64_t)w);
    simscreen_lock(&fb->lock);
    if (fb->x1 <= fb->x0 || fb->y1 <= fb->y0) {
        fb->x0 = x;
        fb->y0 = y;
        fb->x1 = x + w;
        fb->y1 = y + h;
    } else {
        if (x < fb->x0) fb->x0 = x;
        if (y < fb->y0) fb->y0 = y;
        if (x + w > fb->x1) fb->x1 = x + w;
        if (y + h > fb->y1) fb->y1 = y + h;
    }
    simscreen_unlock(&fb->lock);
    if (__atomic_exchange_n(&fb->pending, 1, __ATOMIC_ACQ_REL) == 0) {
        struct rat_message m = { .type = SIMSCREEN_DAMAGE };
        sys_send((uint64_t)screen_pid, &m);
    }
}

static const struct gpu_backend gpu_sim = {
    .name = "sim",
    .probe = sim_probe,
    .init = sim_init,
    .width = sim_width,
    .height = sim_height,
    .modes = sim_modes,
    .set_mode = sim_set_mode,
    .present = sim_present,
};

int gpu_init(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;
    if (sim_init(NULL) != 0) {
        print("display: no simulator screen (simscreen)\n");
        return -1;
    }
    gpu = &gpu_sim;
    char line[64];
    rat_snprintf(line, sizeof line, "backend sim, %ux%u\n", width, height);
    print(line);
    return 0;
}
