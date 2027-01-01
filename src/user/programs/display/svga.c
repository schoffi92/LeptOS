/*
 * The svga backend: VMware SVGA II, VirtualBox's "VMSVGA" (rat/svga.h has
 * the registers). The card in SVGA mode shows a picture in its video memory
 * at any size it allows, but only redraws what it is told to: after copying
 * a rectangle into video memory, the driver puts an UPDATE command for it
 * into the FIFO, a ring buffer the card reads.
 *
 * Start-up:
 *   1. ID: write SVGA_ID_2 and read it back; a card that cannot speak
 *      version 2 keeps it lower, and is left to the fb backend.
 *   2. the FIFO: set its bounds (MIN, MAX) and empty it (NEXT_CMD = STOP),
 *      then CONFIG_DONE tells the card it may read it.
 *   3. the mode: width, height and 32 bits per pixel, then ENABLE; the card
 *      then says where the screen starts (FB_OFFSET) and its pitch.
 *
 * The FIFO is a ring: commands are written at NEXT_CMD, which the card
 * chases with STOP. When it is full, SYNC asks the card to catch up, and
 * BUSY says when it has. Nothing here waits on an interrupt.
 */

#include "gpu.h"
#include "rat.h"
#include "io.h"
#include <rat/svga.h>

static uint16_t port;                   /* BAR0: the index port; value port + 1 */
static volatile uint32_t *fifo;         /* BAR2 */
static uint8_t *vram;                   /* BAR1 */
static uint64_t vram_size, fifo_size;
static uint32_t caps, fifo_caps;
static uint32_t max_width, max_height;

static uint32_t width, height, pitch_pixels;
static uint32_t *screen;                /* vram + FB_OFFSET */

static uint32_t reg_read(uint32_t index)
{
    outl(port + SVGA_INDEX_PORT, index);
    return inl(port + SVGA_VALUE_PORT);
}

static void reg_write(uint32_t index, uint32_t value)
{
    outl(port + SVGA_INDEX_PORT, index);
    outl(port + SVGA_VALUE_PORT, value);
}

/* ------------------------------------------------------------------------ */
/* The FIFO                                                                 */
/* ------------------------------------------------------------------------ */

static uint32_t fifo_next;      /* where the command being written goes on */
static int fifo_stuck;          /* the card did not catch up: no long waits until it does */

/* Bytes free in the ring (one word always stays: full is not empty). */
static uint32_t fifo_free(void)
{
    uint32_t min = fifo[SVGA_FIFO_MIN], max = fifo[SVGA_FIFO_MAX];
    uint32_t next = fifo[SVGA_FIFO_NEXT_CMD], stop = fifo[SVGA_FIFO_STOP];
    return (stop > next ? stop - next : max - min - (next - stop)) - 4;
}

/* Begin a command of `words`: room for all of it, waiting for the card to
   catch up if need be (a second at most). -1: no room, leave it out. */
static int fifo_begin(uint32_t words)
{
    fifo_next = fifo[SVGA_FIFO_NEXT_CMD];
    if (fifo_free() >= words * 4) {
        fifo_stuck = 0;
        return 0;
    }
    int64_t end = sys_clock() + (fifo_stuck ? 1000000LL : 1000000000LL);
    reg_write(SVGA_REG_SYNC, 1);
    while (reg_read(SVGA_REG_BUSY) && fifo_free() < words * 4)
        if (sys_clock() > end) {
            fifo_stuck = 1;
            return -1;
        }
    return fifo_free() >= words * 4 ? 0 : -1;
}

static void fifo_word(uint32_t value)
{
    fifo[fifo_next / 4] = value;
    fifo_next = fifo_next + 4 == fifo[SVGA_FIFO_MAX] ? fifo[SVGA_FIFO_MIN] : fifo_next + 4;
}

/* The command is whole: the card reads up to NEXT_CMD. */
static void fifo_end(void)
{
    __asm__ volatile("" ::: "memory");  /* the words before the pointer that shows them */
    fifo[SVGA_FIFO_NEXT_CMD] = fifo_next;
}

/* ------------------------------------------------------------------------ */
/* The backend                                                              */
/* ------------------------------------------------------------------------ */

static int svga_probe(const struct display_boot *b)
{
    return b->pci_vendor == SVGA_PCI_VENDOR && b->pci_device == SVGA_PCI_DEVICE &&
           b->bar[0].kind == DISPLAY_BAR_IO && b->bar[0].size >= 2 &&
           b->bar[1].kind == DISPLAY_BAR_MEM && b->bar[2].kind == DISPLAY_BAR_MEM;
}

static int svga_set_mode(uint32_t w, uint32_t h)
{
    if (w == 0 || h == 0 || w > max_width || h > max_height || (uint64_t)w * h * 4 > vram_size)
        return -1;
    reg_write(SVGA_REG_WIDTH, w);
    reg_write(SVGA_REG_HEIGHT, h);
    reg_write(SVGA_REG_BITS_PER_PIXEL, 32);
    reg_write(SVGA_REG_ENABLE, 1);

    uint32_t pitch = reg_read(SVGA_REG_BYTES_PER_LINE);
    uint32_t offset = reg_read(SVGA_REG_FB_OFFSET);
    if (reg_read(SVGA_REG_WIDTH) != w || reg_read(SVGA_REG_HEIGHT) != h ||
        pitch < w * 4 || pitch % 4 || (uint64_t)offset + (uint64_t)pitch * h > vram_size) {
        if (width && (width != w || height != h)) {     /* the card refused: the old mode back */
            reg_write(SVGA_REG_WIDTH, width);
            reg_write(SVGA_REG_HEIGHT, height);
            reg_write(SVGA_REG_BITS_PER_PIXEL, 32);
        }
        return -1;
    }
    width = w;
    height = h;
    pitch_pixels = pitch / 4;
    screen = (uint32_t *)(vram + offset);
    return 0;
}

/* The modes offered, smallest first: the usual 4:3, 16:10 and 16:9 sizes.
   The card could show any size up to MAX_WIDTH x MAX_HEIGHT, but a list is
   what a settings dialog can offer. */
static const struct gpu_mode common_modes[] = {
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 720 },
    { 1280, 800 }, { 1280, 1024 }, { 1366, 768 }, { 1440, 900 }, { 1600, 900 },
    { 1600, 1200 }, { 1680, 1050 }, { 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 },
    { 2560, 1600 }, { 3840, 2160 },
};

static int svga_modes(struct gpu_mode *out, int max)
{
    int n = 0;
    for (unsigned i = 0; i < sizeof common_modes / sizeof common_modes[0] && n < max; i++) {
        const struct gpu_mode *m = &common_modes[i];
        if (m->width <= max_width && m->height <= max_height &&
            (uint64_t)m->width * m->height * 4 <= vram_size)
            out[n++] = *m;
    }
    /* The mode it is in, if it is none of those (VirtualBox's window asked
       for it): in its place by size. */
    int listed = 0;
    for (int i = 0; i < n; i++)
        if (out[i].width == width && out[i].height == height)
            listed = 1;
    if (!listed && width && n < max) {
        int at = n;
        while (at > 0 && (uint64_t)out[at - 1].width * out[at - 1].height > (uint64_t)width * height) {
            out[at] = out[at - 1];
            at--;
        }
        out[at] = (struct gpu_mode){(uint16_t)width, (uint16_t)height};
        n++;
    }
    return n;
}

static int svga_init(const struct display_boot *b)
{
    port = (uint16_t)b->bar[0].phys;
    vram = (uint8_t *)b->bar[1].addr;
    fifo = (volatile uint32_t *)b->bar[2].addr;

    reg_write(SVGA_REG_ID, SVGA_ID_2);
    if (reg_read(SVGA_REG_ID) != SVGA_ID_2)
        return -1;

    caps = reg_read(SVGA_REG_CAPABILITIES);
    vram_size = reg_read(SVGA_REG_VRAM_SIZE);
    fifo_size = reg_read(SVGA_REG_MEM_SIZE);
    max_width = reg_read(SVGA_REG_MAX_WIDTH);
    max_height = reg_read(SVGA_REG_MAX_HEIGHT);
    /* Only what the kernel mapped can be used. */
    if (vram_size > b->bar[1].size || vram_size > DISPLAY_BAR_MAX)
        vram_size = b->bar[1].size < DISPLAY_BAR_MAX ? b->bar[1].size : DISPLAY_BAR_MAX;
    if (fifo_size > b->bar[2].size || fifo_size > DISPLAY_BAR_MAX)
        fifo_size = b->bar[2].size < DISPLAY_BAR_MAX ? b->bar[2].size : DISPLAY_BAR_MAX;

    /* The FIFO's registers take its start; with the extended FIFO, all of
       them (the cursor's among them), else only the first four. */
    uint32_t min = (caps & SVGA_CAP_EXTENDED_FIFO) ? SVGA_FIFO_NUM_REGS * 4 : 4 * 4;
    if (fifo_size < min + 4096)
        return -1;
    fifo[SVGA_FIFO_MIN] = min;
    fifo[SVGA_FIFO_MAX] = (uint32_t)fifo_size;
    fifo[SVGA_FIFO_NEXT_CMD] = min;
    fifo[SVGA_FIFO_STOP] = min;
    reg_write(SVGA_REG_CONFIG_DONE, 1);
    fifo_caps = (caps & SVGA_CAP_EXTENDED_FIFO) ? fifo[SVGA_FIFO_CAPABILITIES] : 0;

    /* Keep the size GRUB chose, so nothing changes yet but the driver. */
    uint32_t w = b->fb_width ? b->fb_width : 1024, h = b->fb_height ? b->fb_height : 768;
    if (svga_set_mode(w, h) != 0)
        return -1;

    char line[128];
    rat_snprintf(line, sizeof line, "svga: VRAM %lu MiB, FIFO %lu KiB, max %ux%u, caps %x, FIFO caps %x\n",
                 (unsigned long)(vram_size >> 20), (unsigned long)(fifo_size >> 10),
                 max_width, max_height, caps, fifo_caps);
    print(line);
    return 0;
}

static uint32_t svga_width(void)
{
    return width;
}

static uint32_t svga_height(void)
{
    return height;
}

static void svga_present(const uint32_t *image, uint32_t stride, int x, int y, int w, int h)
{
    for (int row = 0; row < h; row++)
        gpu_copy_pixels(screen + (uint64_t)(y + row) * pitch_pixels + x,
                        image + (uint64_t)(y + row) * stride + x, (uint64_t)w);
    if (fifo_begin(5) < 0)
        return;
    fifo_word(SVGA_CMD_UPDATE);
    fifo_word((uint32_t)x);
    fifo_word((uint32_t)y);
    fifo_word((uint32_t)w);
    fifo_word((uint32_t)h);
    fifo_end();
}

/*
 * The cursor: the card draws it over the picture, so moving it redraws
 * nothing. Its picture goes in as a FIFO command (DEFINE_ALPHA_CURSOR:
 * ARGB, any alpha); its position in FIFO registers (CURSOR_BYPASS_3):
 * CURSOR_ON, X, Y, then CURSOR_COUNT changed tells the card to look.
 * A card without both keeps the display server's own pointer.
 */
static int svga_cursor_image(const uint32_t *argb, int w, int h, int hx, int hy)
{
    if (!(caps & SVGA_CAP_ALPHA_CURSOR) || !(fifo_caps & SVGA_FIFO_CAP_CURSOR_BYPASS_3) ||
        w <= 0 || h <= 0 || w > 64 || h > 64)
        return -1;
    if (fifo_begin(6 + (uint32_t)(w * h)) < 0)
        return -1;
    fifo_word(SVGA_CMD_DEFINE_ALPHA_CURSOR);
    fifo_word(0);                       /* the cursor's id */
    fifo_word((uint32_t)hx);
    fifo_word((uint32_t)hy);
    fifo_word((uint32_t)w);
    fifo_word((uint32_t)h);
    for (int i = 0; i < w * h; i++)
        fifo_word(argb[i]);
    fifo_end();
    return 0;
}

static void svga_cursor_move(int x, int y, int visible)
{
    fifo[SVGA_FIFO_CURSOR_ON] = visible ? 1 : 0;
    fifo[SVGA_FIFO_CURSOR_X] = (uint32_t)x;
    fifo[SVGA_FIFO_CURSOR_Y] = (uint32_t)y;
    __asm__ volatile("" ::: "memory");
    fifo[SVGA_FIFO_CURSOR_COUNT] = fifo[SVGA_FIFO_CURSOR_COUNT] + 1;
}

const struct gpu_backend gpu_svga = {
    .name = "svga",
    .probe = svga_probe,
    .init = svga_init,
    .width = svga_width,
    .height = svga_height,
    .modes = svga_modes,
    .set_mode = svga_set_mode,
    .present = svga_present,
    .cursor_image = svga_cursor_image,
    .cursor_move = svga_cursor_move,
};
