/*
 * The intel backend: Intel integrated graphics, display version 7 to 10
 * (Haswell, Broadwell, Skylake to Comet Lake, Apollo and Gemini Lake: HD
 * 5000 and 6000, HD 500s and 600s) and 12 to 13 (Tiger Lake, Rocket Lake,
 * Alder Lake, Raptor Lake); rat/intel_gpu.h has the registers.
 *
 * Written without the hardware to try it on, so it starts from what the
 * firmware (GOP or VBE) left running and changes as little as it can.
 * Setting a mode from nothing -- clocks, the port's PHY, DisplayPort link
 * training, the laptop panel's power sequence -- is a different and much
 * larger job, and a wrong guess there leaves a black screen.
 *
 * What the firmware left, in the order the picture travels:
 *
 *   plane 1 of pipe P   reads the picture from graphics memory: PLANE_SURF
 *                       is its address in the global GTT, PLANE_STRIDE its
 *                       pitch, PLANE_SIZE its size, PLANE_CTL the format
 *   pipe P              blends the planes (and the cursor) into one picture
 *                       of PIPESRC's size; a scaler may stretch it
 *   transcoder P        sends it out with the monitor's timing (TRANS_*);
 *                       up to display 10 a laptop's panel has its own, EDP,
 *                       which any pipe can feed
 *
 * GRUB's framebuffer is that same picture, seen through BAR2 (the
 * aperture, a window onto graphics memory): fb_phys = aperture + SURF. So
 * the backend looks for the one running transcoder, reads its pipe and
 * plane, and checks they describe GRUB's framebuffer. If anything does
 * not match, it says no and the fb backend takes the screen, unchanged.
 *
 * Until the check passes it only reads. Once it drives the screen, it
 * asks the monitor for its EDID (edid.h), over the port the transcoder
 * drives: DisplayPort and a laptop's eDP panel answer on the port's AUX
 * channel, HDMI and DVI on GMBUS, the display's I2C. Both are requests
 * to the monitor; neither changes the picture. It logs what it found
 * (the first thing to read on a real machine) and draws like the fb
 * backend.
 *
 * Screen modes without touching the monitor's timing: the transcoder
 * keeps sending the mode the firmware set (the "native" one, usually the
 * panel's own), and a smaller picture is stretched up to it by one of the
 * pipe's scalers, keeping its shape (black bars where it does not fill).
 * A mode change writes only the pipe's source size, the scaler's window
 * and the plane's size and stride; the picture stays in the firmware's
 * surface, so a mode must fit in it.
 *
 * The hardware cursor is the pipe's cursor plane, reading a 64x64 ARGB
 * picture from graphics memory: a DMA page of ours, given a graphics
 * address by writing GTT entries (unused ones near the top of the
 * aperture), then read back through the aperture to prove the mapping
 * before the plane is pointed at it. A plane also needs its share of the
 * display buffer and its watermarks; the backend does not program those
 * -- a wrong guess disturbs the whole screen -- so it uses the cursor only
 * if the firmware set them up, and otherwise the display server draws
 * the pointer itself.
 *
 * Display 7 and 8 have an older primary plane, a "panel fitter" in place of
 * the scalers, fixed display buffers and another AUX clock: classic() below
 * marks those places.
 *
 * tools/intel-check builds this file on the build machine against fake
 * registers (INTEL_HOST_MMIO): a few machines as their firmware left them.
 */

#include "gpu.h"
#include "rat.h"
#include "edid.h"
#include <rat/intel_gpu.h>

/* ------------------------------------------------------------------------ */
/* Registers                                                                */
/* ------------------------------------------------------------------------ */

#ifdef INTEL_HOST_MMIO
uint32_t intel_host_read(uint32_t offset);
void intel_host_write(uint32_t offset, uint32_t value);
uint32_t intel_host_aperture_read(uint64_t offset);
static uint32_t ap_read(uint64_t offset) { return intel_host_aperture_read(offset); }
static uint32_t rd(uint32_t offset) { return intel_host_read(offset); }
static void wr(uint32_t offset, uint32_t value) { intel_host_write(offset, value); }
#else
static volatile uint32_t *mmio;         /* BAR0, uncached */
static uint32_t rd(uint32_t offset) { return mmio[offset / 4]; }
static void wr(uint32_t offset, uint32_t value) { mmio[offset / 4] = value; }
static volatile uint32_t *aperture_map; /* BAR2 */
static uint32_t ap_read(uint64_t offset) { return aperture_map[offset / 4]; }
#endif

/* How long to poll a status register: reads, each one a trip to the
   device (around a microsecond), so about a quarter of a second. */
#define POLL_READS 250000

/* ------------------------------------------------------------------------ */
/* Which chips                                                              */
/* ------------------------------------------------------------------------ */

/* How GMBUS pins are numbered: by the PCH beside the graphics. */
enum gmbus_pins { PINS_LPT, PINS_SPT, PINS_CNP, PINS_BXT, PINS_ICP };

struct intel_chip {
    const char *name;
    uint8_t display;            /* display version: 7 to 13 */
    uint8_t pipes;              /* 3 or 4, the EDP transcoder not counted */
    uint8_t pins;               /* enum gmbus_pins */
    const uint16_t *ids;        /* PCI device ids; 0 ends them */
};

/* i915's pciids.h; display versions from intel_display_device.c. */
static const uint16_t haswell[] = {
    0x0402, 0x0406, 0x040A, 0x040B, 0x040E, 0x0412, 0x0416, 0x041A, 0x041B, 0x041E,
    0x0422, 0x0426, 0x042A, 0x042B, 0x042E, 0x0A02, 0x0A06, 0x0A0A, 0x0A0B, 0x0A0E,
    0x0A12, 0x0A16, 0x0A1A, 0x0A1B, 0x0A1E, 0x0A22, 0x0A26, 0x0A2A, 0x0A2B, 0x0A2E,
    0x0C02, 0x0C06, 0x0C0A, 0x0C0B, 0x0C0E, 0x0C12, 0x0C16, 0x0C1A, 0x0C1B, 0x0C1E,
    0x0C22, 0x0C26, 0x0C2A, 0x0C2B, 0x0C2E, 0x0D02, 0x0D06, 0x0D0A, 0x0D0B, 0x0D0E,
    0x0D12, 0x0D16, 0x0D1A, 0x0D1B, 0x0D1E, 0x0D22, 0x0D26, 0x0D2A, 0x0D2B, 0x0D2E,
    0
};
static const uint16_t broadwell[] = {
    0x1602, 0x1606, 0x160A, 0x160B, 0x160D, 0x160E, 0x1612, 0x1616, 0x161A, 0x161B,
    0x161D, 0x161E, 0x1622, 0x1626, 0x162A, 0x162B, 0x162D, 0x162E, 0x1632, 0x1636,
    0x163A, 0x163B, 0x163D, 0x163E,
    0
};
static const uint16_t skylake[] = {
    0x1902, 0x1906, 0x190A, 0x190B, 0x190E, 0x1912, 0x1913, 0x1915, 0x1916, 0x1917,
    0x191A, 0x191B, 0x191D, 0x191E, 0x1921, 0x1923, 0x1926, 0x1927, 0x192A, 0x192B,
    0x192D, 0x1932, 0x193A, 0x193B, 0x193D,
    0
};
static const uint16_t apollo_lake[] = {
    0x0A84, 0x1A84, 0x1A85, 0x5A84, 0x5A85,
    0
};
static const uint16_t kaby_lake[] = {
    0x5902, 0x5906, 0x5908, 0x590A, 0x590B, 0x590E, 0x5912, 0x5913, 0x5915, 0x5916,
    0x5917, 0x591A, 0x591B, 0x591C, 0x591D, 0x591E, 0x5921, 0x5923, 0x5926, 0x5927,
    0x593B, 0x87C0,
    0
};
static const uint16_t gemini_lake[] = {
    0x3184, 0x3185,
    0
};
static const uint16_t coffee_lake[] = {
    0x3E90, 0x3E91, 0x3E92, 0x3E93, 0x3E94, 0x3E96, 0x3E98, 0x3E99, 0x3E9A, 0x3E9B,
    0x3E9C, 0x3EA5, 0x3EA6, 0x3EA7, 0x3EA8, 0x3EA9, 0x87CA,
    0
};
static const uint16_t whiskey_lake[] = {
    0x3EA0, 0x3EA1, 0x3EA2, 0x3EA3, 0x3EA4,
    0
};
static const uint16_t comet_lake[] = {
    0x9B21, 0x9B41, 0x9BA2, 0x9BA4, 0x9BA5, 0x9BA8, 0x9BAA, 0x9BAC, 0x9BC2, 0x9BC4,
    0x9BC5, 0x9BC6, 0x9BC8, 0x9BCA, 0x9BCC, 0x9BE6, 0x9BF6,
    0
};
static const uint16_t tiger_lake[] = {
    0x9A60, 0x9A68, 0x9A70, 0x9A40, 0x9A49, 0x9A59, 0x9A78, 0x9AC0, 0x9AC9, 0x9AD9,
    0x9AF8,
    0
};
static const uint16_t rocket_lake[] = {
    0x4C80, 0x4C8A, 0x4C8B, 0x4C8C, 0x4C90, 0x4C9A,
    0
};
static const uint16_t alder_lake_s[] = {
    0x4680, 0x4682, 0x4688, 0x468A, 0x468B, 0x4690, 0x4692, 0x4693,
    0
};
static const uint16_t raptor_lake_s[] = {
    0xA780, 0xA781, 0xA782, 0xA783, 0xA788, 0xA789, 0xA78A, 0xA78B,
    0
};
static const uint16_t alder_lake_p[] = {
    0x46A0, 0x46A1, 0x46A2, 0x46A3, 0x46A6, 0x46A8, 0x46AA, 0x462A, 0x4626, 0x4628,
    0x46B0, 0x46B1, 0x46B2, 0x46B3, 0x46C0, 0x46C1, 0x46C2, 0x46C3,
    0
};
static const uint16_t alder_lake_n[] = {
    0x46D0, 0x46D1, 0x46D2, 0x46D3, 0x46D4,
    0
};
static const uint16_t raptor_lake_p[] = {
    0xA720, 0xA7A0, 0xA7A8, 0xA7AA, 0xA7AB,
    0
};
static const uint16_t raptor_lake_u[] = {
    0xA721, 0xA7A1, 0xA7A9, 0xA7AC, 0xA7AD,
    0
};

static const struct intel_chip chips[] = {
    {"Haswell", 7, 3, PINS_LPT, haswell},
    {"Broadwell", 8, 3, PINS_LPT, broadwell},
    {"Skylake", 9, 3, PINS_SPT, skylake},
    {"Apollo Lake", 9, 3, PINS_BXT, apollo_lake},
    {"Kaby Lake", 9, 3, PINS_SPT, kaby_lake},
    {"Gemini Lake", 10, 3, PINS_BXT, gemini_lake},
    {"Coffee Lake", 9, 3, PINS_CNP, coffee_lake},
    {"Whiskey Lake", 9, 3, PINS_CNP, whiskey_lake},
    {"Comet Lake", 9, 3, PINS_CNP, comet_lake},
    {"Tiger Lake", 12, 4, PINS_ICP, tiger_lake},
    {"Rocket Lake", 12, 3, PINS_ICP, rocket_lake},
    {"Alder Lake-S", 12, 4, PINS_ICP, alder_lake_s},
    {"Raptor Lake-S", 12, 4, PINS_ICP, raptor_lake_s},
    {"Alder Lake-P", 13, 4, PINS_ICP, alder_lake_p},
    {"Alder Lake-N", 13, 4, PINS_ICP, alder_lake_n},
    {"Raptor Lake-P", 13, 4, PINS_ICP, raptor_lake_p},
    {"Raptor Lake-U", 13, 4, PINS_ICP, raptor_lake_u},
};

static const struct intel_chip *find_chip(uint16_t device)
{
    for (unsigned i = 0; device && i < sizeof chips / sizeof chips[0]; i++)
        for (const uint16_t *id = chips[i].ids; *id; id++)
            if (*id == device)
                return &chips[i];
    return 0;
}

/* ------------------------------------------------------------------------ */
/* State                                                                    */
/* ------------------------------------------------------------------------ */

static const struct intel_chip *chip;
static uint16_t device_id;
static int trans;                       /* the running transcoder: 0 = A, or INTEL_TRANS_EDP */
static int pipe;                        /* the pipe it sends: 0 = A */
static uint32_t native_w, native_h;     /* what the transcoder sends */
static uint32_t width, height, pitch_pixels;
static uint32_t *screen;
static struct edid_info monitor;
static int have_edid;
static uint32_t surface;                /* PLANE_SURF: the picture's graphics address */
static uint64_t surface_bytes;          /* how much of it is known to be ours */
static int scaler = -1;                 /* the pipe scaler modes use; -1 = none */
static uint64_t aperture_size;          /* how much of BAR2 is mapped */

/* The hardware cursor. */
#define CURSOR_SIZE   64
#define CURSOR_BYTES  (CURSOR_SIZE * CURSOR_SIZE * 4)  /* 16 KiB: 4 GTT pages */
#define CURSOR_MAPPED (CURSOR_BYTES + 2 * 4096)  /* and 2 entries beyond, which the
                                                    display may look up (PRM, CUR_BASE) */
static int cursor_state;                /* 0 = not tried, 1 = ready, -1 = not to be used */
static uint32_t *cursor_mem;            /* the DMA pages */
static uint32_t cursor_gfx;             /* their graphics address */
static uint32_t cursor_ctl;             /* CURCNTR when shown */
static int cursor_hx, cursor_hy, cursor_shown;

/* Haswell and Broadwell: the older plane, panel fitter, watermarks, AUX. */
static int classic(void)
{
    return chip->display < 9;
}

static void say(const char *s)
{
    print("intel: ");
    print(s);
}

/* ------------------------------------------------------------------------ */
/* EDID over DP AUX (DisplayPort, eDP)                                      */
/* ------------------------------------------------------------------------ */

/* AUX requests (the top 4 bits of byte 0) and replies (byte 0 >> 4). */
#define AUX_I2C_WRITE   0x0
#define AUX_I2C_READ    0x1
#define AUX_I2C_MOT     0x4             /* "middle of transaction": no stop yet */
#define AUX_REPLY_DEFER 0xA             /* native or I2C defer bits */
#define DDC_ADDRESS     0x50

/* The channel's registers. On Haswell and Broadwell only port A's is in
   the processor's half; the others are in the PCH. */
static uint32_t aux_ctl(int port)
{
    return INTEL_AUX_CTL(port) + (classic() && port > 0 ? INTEL_AUX_PCH : 0);
}

static uint32_t aux_data(int port, int i)
{
    return INTEL_AUX_DATA(port, i) + (classic() && port > 0 ? INTEL_AUX_PCH : 0);
}

static uint32_t aux_divider;            /* display 7, 8: the clock divider in use */

/* One AUX transaction on port's channel: send req, receive into reply.
   The reply's length, or -1. Bytes go into the data registers big-end
   first, as i915 packs them. */
static int aux_transfer(int port, const uint8_t *req, int req_len, uint8_t *reply, int reply_max)
{
    int n;
    for (n = 0; n < POLL_READS && (rd(aux_ctl(port)) & AUX_SEND_BUSY); n++)
        ;
    if (n == POLL_READS)
        return -1;
    for (int i = 0; i < (req_len + 3) / 4; i++) {
        uint32_t word = 0;
        for (int k = 0; k < 4; k++)
            if (i * 4 + k < req_len)
                word |= (uint32_t)req[i * 4 + k] << (24 - 8 * k);
        wr(aux_data(port, i), word);
    }
    /* Start, and clear the status bits. Then i915's skl_get_aux_send_ctl:
       the longest timeout, the sync pulses DisplayPort asks for (32; 18);
       or its g4x_get_aux_send_ctl: the precharge and the clock divider. */
    uint32_t how = classic() ? AUX_TIME_OUT_600US | AUX_PRECHARGE_2US(3) | aux_divider
                             : AUX_TIME_OUT_MAX | AUX_FW_SYNC_PULSE(18) | AUX_SYNC_PULSE(32);
    wr(aux_ctl(port), AUX_SEND_BUSY | AUX_DONE | AUX_INTERRUPT | AUX_TIME_OUT_ERROR |
                      AUX_RECEIVE_ERROR | AUX_MESSAGE_SIZE(req_len) | how);
    uint32_t status = 0;
    for (n = 0; n < POLL_READS; n++) {
        status = rd(aux_ctl(port));
        if (!(status & AUX_SEND_BUSY))
            break;
    }
    /* Clear what it reported, as i915 does. */
    wr(aux_ctl(port), (status & ~AUX_SEND_BUSY) | AUX_DONE | AUX_TIME_OUT_ERROR |
                            AUX_RECEIVE_ERROR);
    if (n == POLL_READS || (status & (AUX_TIME_OUT_ERROR | AUX_RECEIVE_ERROR)) ||
        !(status & AUX_DONE))
        return -1;
    int got = (int)AUX_MESSAGE_SIZE_OF(status);
    if (got > 20)
        got = 20;
    if (got > reply_max)
        got = reply_max;
    for (int i = 0; i < got; i++)
        reply[i] = (uint8_t)(rd(aux_data(port, i / 4)) >> (24 - 8 * (i % 4)));
    return got;
}

/* An I2C-over-AUX message, retried while the monitor defers. The data
   bytes the reply carries (after its status byte), or -1. When reading, no
   more than the `length` asked for go to out: a monitor may send more. */
static int aux_i2c(int port, uint8_t request, const uint8_t *data, int length, int read,
                   uint8_t *out)
{
    uint8_t req[20], reply[20];
    int req_len = 3;
    req[0] = (uint8_t)(request << 4);
    req[1] = 0;
    req[2] = DDC_ADDRESS;
    if (length > 0) {                   /* not an address-only message */
        req[3] = (uint8_t)(length - 1);
        req_len = 4;
        if (!read)
            for (int i = 0; i < length; i++)
                req[req_len++] = data[i];
    }
    int failed = 0;
    for (int attempt = 0; attempt < 32; attempt++) {
        int got = aux_transfer(port, req, req_len, reply, sizeof reply);
        if (got < 1) {
            if (++failed > 3)           /* the PRM: at least 3 retries */
                return -1;
            continue;
        }
        uint8_t code = reply[0] >> 4;
        if (code & AUX_REPLY_DEFER)
            continue;
        if (code != 0)
            return -1;                  /* a NACK */
        int bytes = got - 1;
        if (read && bytes > length)
            bytes = length;
        for (int i = 0; i < bytes && out; i++)
            out[i] = reply[i + 1];
        return bytes;
    }
    return -1;
}

/* EDID block 0 over the port's AUX channel: write the offset 0, read it
   16 bytes at a time, then end the I2C transaction. */
static int aux_try_edid(int port, uint8_t *edid)
{
    uint8_t zero = 0;
    int ok = aux_i2c(port, AUX_I2C_WRITE | AUX_I2C_MOT, &zero, 1, 0, 0) >= 0;
    for (int at = 0; ok && at < EDID_BLOCK;) {
        int left = EDID_BLOCK - at;             /* (a short reply before: less than 16) */
        int got = aux_i2c(port, AUX_I2C_READ | AUX_I2C_MOT, 0, left < 16 ? left : 16, 1, edid + at);
        if (got <= 0)
            ok = 0;
        else
            at += got;
    }
    aux_i2c(port, AUX_I2C_READ, 0, 0, 1, 0);       /* the stop */
    return ok ? 0 : -1;
}

/* The same, whatever the AUX clock needs. Haswell and Broadwell divide it
   down to 2 MHz from the display clock (port A) or the PCH's (the others):
   the divider the firmware used is still in the register; if not, the ones
   these clocks can need (i915's hsw_get_aux_clock_divider). */
static int aux_read_edid(int port, uint8_t *edid)
{
    static const uint16_t cpu[] = {225, 270, 169, 338, 0};     /* 450, 540, 337.5, 675 MHz */
    static const uint16_t pch[] = {12, 63, 72, 0};             /* 24, 125 MHz */
    if (!classic())
        return aux_try_edid(port, edid);
    uint32_t left = AUX_CLOCK_DIVIDER(rd(aux_ctl(port)));
    if (left) {
        aux_divider = left;
        if (aux_try_edid(port, edid) == 0)
            return 0;
    }
    for (const uint16_t *d = port == 0 ? cpu : pch; *d; d++) {
        aux_divider = *d;
        if (*d != left && aux_try_edid(port, edid) == 0)
            return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------------ */
/* EDID over GMBUS (HDMI, DVI)                                              */
/* ------------------------------------------------------------------------ */

static int gmbus_wait(uint32_t bits)
{
    for (int n = 0; n < POLL_READS; n++) {
        uint32_t st = rd(INTEL_GMBUS2);
        if (st & GMBUS_SATOER)
            return -1;                  /* nobody acknowledged */
        if (st & bits)
            return 0;
    }
    return -1;
}

/* EDID block 0 from the DDC on GMBUS pin pair `pin`: one read of 128
   bytes from offset 0 (an "index" cycle), 4 bytes per HW_RDY. */
static int gmbus_read_edid(int pin, uint8_t *edid)
{
    int ok = 1;
    wr(INTEL_GMBUS0, (uint32_t)pin);    /* the pin pair, 100 kHz */
    wr(INTEL_GMBUS1, GMBUS_SW_RDY | GMBUS_CYCLE_INDEX | GMBUS_CYCLE_WAIT |
                     GMBUS_BYTE_COUNT(EDID_BLOCK) | GMBUS_INDEX(0) |
                     GMBUS_ADDR(DDC_ADDRESS) | GMBUS_READ);
    for (int at = 0; ok && at < EDID_BLOCK; at += 4) {
        if (gmbus_wait(GMBUS_HW_RDY) != 0) {
            ok = 0;
            break;
        }
        uint32_t word = rd(INTEL_GMBUS3);
        for (int k = 0; k < 4 && at + k < EDID_BLOCK; k++)
            edid[at + k] = (uint8_t)(word >> (8 * k));
    }
    if (ok && gmbus_wait(GMBUS_HW_WAIT_PHASE) == 0) {
        wr(INTEL_GMBUS1, GMBUS_SW_RDY | GMBUS_CYCLE_STOP);
        for (int n = 0; n < POLL_READS && (rd(INTEL_GMBUS2) & GMBUS_ACTIVE); n++)
            ;
    } else {
        ok = 0;
        wr(INTEL_GMBUS1, GMBUS_SW_CLR_INT);          /* reset the controller */
        wr(INTEL_GMBUS1, 0);
    }
    wr(INTEL_GMBUS0, 0);                /* no pin: the bus is free */
    return ok ? 0 : -1;
}

/* The GMBUS pin pair of a port (port 0 = A), or 0: it has none. */
static int gmbus_pin(int port)
{
    static const uint8_t lpt[] = {0, 5, 4, 6, 0}, cnp[] = {0, 1, 2, 4, 0};
    if (chip->pins == PINS_ICP)
        return port < INTEL_PORT_TC1 ? port + 1 : 9 + (port - INTEL_PORT_TC1);
    if (port > 4)
        return 0;
    return chip->pins == PINS_LPT || chip->pins == PINS_SPT ? lpt[port] : cnp[port];
}

/* The pin pairs worth trying, 0 at the end. */
static const uint8_t *gmbus_try(void)
{
    static const uint8_t lpt[] = {5, 4, 6, 0}, bxt[] = {1, 2, 3, 0};
    static const uint8_t either[] = {1, 2, 4, 5, 6, 0};        /* Skylake's PCH or the next */
    static const uint8_t icp[] = {1, 2, 3, 4, 5, 9, 10, 11, 12, 13, 14, 0};
    switch (chip->pins) {
    case PINS_LPT: return lpt;
    case PINS_BXT: return bxt;
    case PINS_ICP: return icp;
    default:       return either;
    }
}

/* Some chips stop the clock GMBUS, or the PCH's AUX channels, need. Hold it
   on while asking the monitor; the register's old value comes back after. */
static uint32_t clock_reg, clock_old;

static void clock_hold(void)
{
    uint32_t bit = 0;
    clock_reg = INTEL_SOUTH_DSPCLK_GATE;
    if (chip->pins == PINS_BXT) {
        clock_reg = INTEL_CLKGATE_DIS_4;
        bit = BXT_GMBUS_GATING_DIS;
    } else if (chip->pins == PINS_SPT || chip->pins == PINS_CNP) {
        bit = PCH_GMBUS_GATING_DIS;
    } else if (chip->display == 7 ? device_id >> 8 == 0x0A
                                  : chip->display == 8 && ((device_id & 0xF) == 0x6 ||
                                    (device_id & 0xF) == 0xB || (device_id & 0xF) == 0xE)) {
        bit = PCH_LP_PARTITION_ON;      /* the U and Y processors */
    }
    if (!bit) {
        clock_reg = 0;
        return;
    }
    clock_old = rd(clock_reg);
    wr(clock_reg, clock_old | bit);
}

static void clock_release(void)
{
    if (clock_reg)
        wr(clock_reg, clock_old);
}

/* Is the panel refreshing itself? Then its AUX channel is not ours. */
static int self_refresh(void)
{
    if (trans != INTEL_TRANS_EDP)
        return 0;
    if (chip->display == 7)
        return (rd(INTEL_SRD_CTL_HSW) & SRD_ENABLE) != 0;
    return ((rd(INTEL_SRD_CTL_EDP) |
             (chip->display >= 9 ? rd(INTEL_PSR2_CTL_EDP) : 0)) & SRD_ENABLE) != 0;
}

/* ------------------------------------------------------------------------ */
/* The monitor                                                              */
/* ------------------------------------------------------------------------ */

static void port_name(int port, char *out, int size)
{
    if (port < 0 || port > 8)
        rat_snprintf(out, (size_t)size, "port ?");
    else if (port < INTEL_PORT_TC1 || chip->display < 12)
        rat_snprintf(out, (size_t)size, "port %c", 'A' + port);
    else
        rat_snprintf(out, (size_t)size, "port %c (TC%d)", 'A' + port, port - INTEL_PORT_TC1 + 1);
}

static const char *trans_name(int t)
{
    static const char *const names[INTEL_PIPES] = {"A", "B", "C", "D"};
    return t == INTEL_TRANS_EDP ? "EDP" : names[t];
}

static void log_monitor(const char *how)
{
    char line[160];
    rat_snprintf(line, sizeof line, "monitor (EDID %u.%u over %s): %s, %s %04x, native %ux%u at %u Hz, %ux%u mm\n",
                 monitor.version, monitor.revision, how, monitor.name[0] ? monitor.name : "no name",
                 monitor.vendor, monitor.product, monitor.preferred.width, monitor.preferred.height,
                 monitor.preferred.refresh, monitor.width_mm, monitor.height_mm);
    say(line);
    int len = rat_snprintf(line, sizeof line, "its modes:");
    for (int i = 0; i < monitor.count; i++) {
        if (len > (int)sizeof line - 16) {
            rat_snprintf(line + len, sizeof line - (size_t)len, "\n");
            say(line);
            len = rat_snprintf(line, sizeof line, "its modes:");
        }
        len += rat_snprintf(line + len, sizeof line - (size_t)len, " %ux%u", monitor.modes[i].width,
                            monitor.modes[i].height);
    }
    rat_snprintf(line + len, sizeof line - (size_t)len, "\n");
    say(line);
}

/* Ask the monitor on the running transcoder's port for its EDID. */
static void read_monitor(void)
{
    char line[160], name[24];
    uint8_t edid[EDID_BLOCK];
    uint32_t func = rd(INTEL_TRANS_DDI_FUNC_CTL(trans));
    int mode = DDI_FUNC_MODE(func);
    int port = trans == INTEL_TRANS_EDP ? 0 : chip->display < 12 ? DDI_FUNC_PORT_HSW(func)
                                                                 : DDI_FUNC_PORT(func);
    static const char *const modes[8] = {"HDMI", "DVI", "DisplayPort", "DisplayPort MST",
                                         "FDI (VGA)", "mode 5", "mode 6", "mode 7"};
    port_name(port, name, sizeof name);
    rat_snprintf(line, sizeof line, "transcoder %s drives %s as %s (TRANS_DDI_FUNC_CTL %08x)\n",
                 trans_name(trans), name, modes[mode], func);
    say(line);
    have_edid = 0;
    if (!(func & DDI_FUNC_ENABLE) || port < 0 || port > 8) {
        say("no port: no EDID\n");
        return;
    }

    if (self_refresh()) {
        say("the panel refreshes itself: no EDID\n");
        return;
    }

    int r = -1;
    char how[32] = "";
    clock_hold();
    if (mode == DDI_MODE_DP_SST || mode == DDI_MODE_DP_MST) {
        /* Skylake's port E has no channel of its own: usually A's. */
        int channel = chip->display < 12 && port == 4 ? 0 : port;
        rat_snprintf(how, sizeof how, "AUX %c", 'A' + channel);
        if (aux_read_edid(channel, edid) == 0)
            r = edid_parse(edid, sizeof edid, &monitor);
    } else if (mode == DDI_MODE_HDMI || mode == DDI_MODE_DVI) {
        /* The expected pin pair first; then the others, as the pin
           numbers are not certain on every PCH. */
        const uint8_t *pins = gmbus_try();
        int first = gmbus_pin(port);
        for (int i = first ? -1 : 0; (i < 0 || pins[i]) && r != EDID_OK; i++) {
            int pin = i < 0 ? first : pins[i];
            if (i >= 0 && pin == first)
                continue;
            if (gmbus_read_edid(pin, edid) == 0) {
                r = edid_parse(edid, sizeof edid, &monitor);
                rat_snprintf(how, sizeof how, "GMBUS pin %d", pin);
            }
        }
    } else if (mode == DDI_MODE_FDI && classic()) {
        rat_snprintf(how, sizeof how, "GMBUS pin 2, VGA");
        if (gmbus_read_edid(2, edid) == 0)
            r = edid_parse(edid, sizeof edid, &monitor);
    }
    clock_release();
    if (r != EDID_OK) {
        rat_snprintf(line, sizeof line, "no EDID from the monitor (%s)\n",
                     r == -1 ? "no answer" : edid_error(r));
        say(line);
        return;
    }
    have_edid = 1;
    log_monitor(how);
}

/* ------------------------------------------------------------------------ */
/* The backend                                                              */
/* ------------------------------------------------------------------------ */

/* The scalers of a pipe, n = 0 or 1. Display 7 and 8 have one, the panel
   fitter; display 9 and 10 have two, but pipe C one. */
static int scaler_count(void)
{
    if (classic())
        return 1;
    return chip->display < 11 && pipe == 2 ? 1 : 2;
}

static uint32_t scaler_ctl(int n)
{
    return rd(classic() ? INTEL_PF_CTL(pipe) : INTEL_PS_CTRL(pipe, n));
}

/* Is it stretching the whole pipe (not off, not at work for one plane)? */
static int scaler_on_pipe(int n)
{
    uint32_t ctl = scaler_ctl(n);
    if (classic())
        return (ctl & PF_ENABLE) != 0;
    return (ctl & PS_SCALER_EN) && (ctl & PS_BINDING_MASK) == 0;
}

/* Choose the scaler for other modes: the one the firmware already uses
   for the whole pipe, if any, else one that is off. */
static void choose_scaler(void)
{
    scaler = -1;
    for (int pass = 0; pass < 2 && scaler < 0; pass++)
        for (int n = 0; n < scaler_count() && scaler < 0; n++)
            if (pass == 0 ? scaler_on_pipe(n) : !(scaler_ctl(n) & PS_SCALER_EN))
                scaler = n;
    if (scaler < 0) {
        say(scaler_count() == 2 ? "both pipe scalers are in use: one mode only\n"
                                : "the pipe's scaler is in use: one mode only\n");
        return;
    }
    if (rd(INTEL_TRANSCONF(trans)) & TRANSCONF_INTERLACED) {
        say("the screen is interlaced: one mode only\n");
        scaler = -1;
        return;
    }
    if (chip->display < 11 && (native_w > 4096 || native_h > 4096)) {
        say("the screen is larger than the scaler can fill: one mode only\n");
        scaler = -1;
        return;
    }
    if (chip->display == 7) {
        /* Haswell's fitters can be lent to another pipe, and pipe A can
           reach the panel on a path that goes past its fitter (to leave a
           power well off). Changing that path needs the pipe stopped. */
        uint32_t func = rd(INTEL_TRANS_DDI_FUNC_CTL(trans));
        if (scaler_on_pipe(0) ? PF_PIPE_SEL_HSW_OF(scaler_ctl(0)) != pipe
                              : trans == INTEL_TRANS_EDP &&
                                DDI_FUNC_EDP_INPUT(func) == DDI_EDP_INPUT_A_ON) {
            say("the panel fitter is not on this pipe's path: one mode only\n");
            scaler = -1;
        }
    }
}

static int intel_probe(const struct display_boot *b)
{
    return b->pci_vendor == INTEL_PCI_VENDOR && b->pci_class == 0x03 &&
           find_chip(b->pci_device) != 0;
}

/* Read what the firmware left and check it is GRUB's framebuffer. */
static int intel_init(const struct display_boot *b)
{
    char line[160];
    chip = find_chip(b->pci_device);
    device_id = b->pci_device;
    const struct display_bar *regs = &b->bar[0], *aperture = &b->bar[2];
    if (!chip || regs->kind != DISPLAY_BAR_MEM || !regs->addr || regs->size < (chip->display == 7 ? 0x400000 : 0x1000000)) {
        say("BAR0 (the registers) is not mapped\n");
        return -1;
    }
#ifndef INTEL_HOST_MMIO
    mmio = (volatile uint32_t *)regs->addr;
#endif
    rat_snprintf(line, sizeof line, "%s, display version %u, device %04x\n",
                 chip->name, chip->display, b->pci_device);
    say(line);
    uint32_t wells = rd(INTEL_PWR_WELL_CTL2);
    static const char *const well_names[9] = {"PW1", "PW2", "PW3", "PW4", "PW5",
                                              "PW_A", "PW_B", "PW_C", "PW_D"};
    if (chip->display < 12)             /* the firmware asks in CTL1 */
        wells |= rd(INTEL_PWR_WELL_CTL1);
    int len = rat_snprintf(line, sizeof line, "power wells %08x, on:", wells);
    if (chip->display < 12) {
        if (!classic() && (wells & PWR_WELL_STATE(14)))
            len += rat_snprintf(line + len, sizeof line - (size_t)len, " PW1");
        if (wells & PWR_WELL_STATE(15))
            len += rat_snprintf(line + len, sizeof line - (size_t)len, classic() ? " display" : " PW2");
    } else {
        for (int i = 0; i < 9; i++)
            if (wells & PWR_WELL_STATE(i))
                len += rat_snprintf(line + len, sizeof line - (size_t)len, " %s", well_names[i]);
    }
    rat_snprintf(line + len, sizeof line - (size_t)len, "\n");
    say(line);

    /* 1. The running transcoder: enabled and actually running. A register
          in a powered-down well reads 0; all ones means no device at all.
          A laptop's panel (EDP) comes first. */
    int found = -1, running = 0;
    for (int i = chip->display < 12 ? -1 : 0; i < chip->pipes; i++) {
        int t = i < 0 ? INTEL_TRANS_EDP : i;
        uint32_t conf = rd(INTEL_TRANSCONF(t));
        rat_snprintf(line, sizeof line, "transcoder %s: TRANSCONF %08x\n", trans_name(t), conf);
        say(line);
        if (conf != 0xFFFFFFFFu && (conf & TRANSCONF_ENABLE) && (conf & TRANSCONF_STATE)) {
            if (found < 0)
                found = t;
            running++;
        }
    }
    if (found < 0) {
        say("no transcoder is running: left to the fb backend\n");
        return -1;
    }
    if (running > 1)
        say("more than one transcoder runs: using the first\n");
    trans = pipe = found;
    if (trans == INTEL_TRANS_EDP) {
        switch (DDI_FUNC_EDP_INPUT(rd(INTEL_TRANS_DDI_FUNC_CTL(trans)))) {
        case DDI_EDP_INPUT_A_ON:
        case DDI_EDP_INPUT_A_ONOFF: pipe = 0; break;
        case DDI_EDP_INPUT_B_ONOFF: pipe = 1; break;
        case DDI_EDP_INPUT_C_ONOFF: pipe = 2; break;
        default:
            say("transcoder EDP names no pipe: left to the fb backend\n");
            return -1;
        }
    }

    uint32_t htotal = rd(INTEL_TRANS_HTOTAL(trans)), vtotal = rd(INTEL_TRANS_VTOTAL(trans));
    uint32_t src = rd(INTEL_PIPESRC(pipe));
    native_w = (htotal & 0xFFFF) + 1;
    native_h = (vtotal & 0xFFFF) + 1;
    rat_snprintf(line, sizeof line,
                 "pipe %c: %ux%u sent (total %ux%u), PIPESRC %ux%u\n", 'A' + pipe,
                 native_w, native_h, (htotal >> 16) + 1, (vtotal >> 16) + 1,
                 (src >> 16) + 1, (src & 0xFFFF) + 1);
    say(line);
    for (int n = 0; n < scaler_count(); n++) {
        uint32_t ps = scaler_ctl(n);
        if (ps & PS_SCALER_EN) {        /* PF_ENABLE is the same bit */
            uint32_t sz = rd(classic() ? INTEL_PF_WIN_SZ(pipe) : INTEL_PS_WIN_SZ(pipe, n));
            rat_snprintf(line, sizeof line, "scaler %d is on: %s %08x, window %ux%u\n",
                         n + 1, classic() ? "PF_CTL" : "PS_CTRL", ps, sz >> 16, sz & 0xFFFF);
            say(line);
        }
    }

    /* 2. Its primary plane. */
    uint32_t ctl = rd(INTEL_PLANE_CTL(pipe)), stride = rd(INTEL_PLANE_STRIDE(pipe));
    uint32_t surf = rd(INTEL_PLANE_SURF(pipe)), offset = rd(INTEL_PLANE_OFFSET(pipe));
    /* The older plane has neither: it fills the pipe's source. */
    uint32_t size = classic() ? (src & 0xFFFF) << 16 | src >> 16 : rd(INTEL_PLANE_SIZE(pipe));
    uint32_t pos = classic() ? 0 : rd(INTEL_PLANE_POS(pipe));
    uint32_t plane_w = (size & 0xFFFF) + 1, plane_h = (size >> 16) + 1;
    uint32_t pitch = classic() ? stride & 0xFFC0 : (stride & 0xFFF) * 64;
    rat_snprintf(line, sizeof line,
                 "plane 1: PLANE_CTL %08x, %ux%u at %u,%u, pitch %u, surface %08x, offset %u,%u\n",
                 ctl, plane_w, plane_h, pos & 0xFFFF, pos >> 16, pitch, surf,
                 offset & 0xFFFF, offset >> 16);
    say(line);

    /* 3. Is it GRUB's framebuffer? */
    const char *why = 0;
    uint32_t format_mask = classic() ? DSP_FORMAT_MASK
                         : chip->display < 11 ? PLANE_CTL_FORMAT_MASK_SKL | PLANE_CTL_ORDER_RGBX
                                              : PLANE_CTL_FORMAT_MASK | PLANE_CTL_ORDER_RGBX;
    if (!(ctl & PLANE_CTL_ENABLE))      /* DSP_ENABLE is the same bit */
        why = "the plane is off";
    else if ((ctl & format_mask) != (classic() ? DSP_FORMAT_XRGB8888 : PLANE_CTL_FORMAT_XRGB8888))
        why = "the plane is not XRGB 8888";
    else if (ctl & (classic() ? DSP_TILED : PLANE_CTL_TILED_MASK))
        why = "the plane is tiled, not linear";
    else if (ctl & (classic() ? DSP_ROTATE_180 : PLANE_CTL_ROTATE_MASK))
        why = "the plane is rotated";
    else if (plane_w != b->fb_width || plane_h != b->fb_height)
        why = "the plane is not the framebuffer's size";
    else if (pitch != b->fb_pitch)
        why = "the plane's pitch is not the framebuffer's";
    else if (offset != 0 || pos != 0)
        why = "the plane does not start at its surface";
    else if (aperture->kind != DISPLAY_BAR_MEM ||
             b->fb_phys != aperture->phys + (surf & PLANE_SURF_ADDR_MASK))
        why = "the framebuffer is not the plane's surface in the aperture (BAR2)";
    else if (!b->fb_addr || b->fb_pitch % 4)
        why = "no framebuffer was handed over";
    if (why) {
        rat_snprintf(line, sizeof line, "%s: left to the fb backend\n", why);
        say(line);
        return -1;
    }

    screen = (uint32_t *)b->fb_addr;
    width = b->fb_width;
    height = b->fb_height;
    pitch_pixels = b->fb_pitch / 4;
    surface = surf & PLANE_SURF_ADDR_MASK;
    surface_bytes = (uint64_t)b->fb_pitch * b->fb_height;
    aperture_size = aperture->size < DISPLAY_BAR_MAX ? aperture->size : DISPLAY_BAR_MAX;
#ifndef INTEL_HOST_MMIO
    aperture_map = (volatile uint32_t *)aperture->addr;
#endif
    cursor_state = 0;
    cursor_shown = 0;
    say("the plane is the boot framebuffer: driving it\n");

    choose_scaler();
    read_monitor();
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Modes                                                                    */
/* ------------------------------------------------------------------------ */

/* The plane's stride is in 64-byte units. */
static uint32_t mode_pitch(uint32_t w)
{
    return (w * 4 + 63) & ~63u;
}

/* Can w x h be shown? No larger than what the transcoder sends (the
   scaler stretches, it does not shrink here), inside the surface, and an
   even width (the pipe's source). */
static int mode_fits(uint32_t w, uint32_t h)
{
    if (w < 640 || h < 480 || w > native_w || h > native_h || w % 2)
        return 0;
    if ((uint64_t)mode_pitch(w) * h > surface_bytes)
        return 0;
    if (scaler < 0 && (w != width || h != height))
        return 0;                       /* no scaler: only the mode it is in */
    return 1;
}

/* The usual sizes, as the svga backend offers them. */
static const struct gpu_mode common_modes[] = {
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 864 }, { 1280, 720 },
    { 1280, 800 }, { 1280, 1024 }, { 1366, 768 }, { 1440, 900 }, { 1600, 900 },
    { 1600, 1200 }, { 1680, 1050 }, { 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 },
    { 2560, 1600 }, { 3840, 2160 },
};

static void add_gpu_mode(struct gpu_mode *out, int *n, int max, uint32_t w, uint32_t h)
{
    if (*n >= max || !mode_fits(w, h))
        return;
    for (int i = 0; i < *n; i++)
        if (out[i].width == w && out[i].height == h)
            return;
    out[(*n)++] = (struct gpu_mode){(uint16_t)w, (uint16_t)h};
}

/* The monitor's own modes, the usual ones, the native one and the one
   it is in; smallest first. */
static int intel_modes(struct gpu_mode *out, int max)
{
    int n = 0;
    add_gpu_mode(out, &n, max, width, height);
    add_gpu_mode(out, &n, max, native_w, native_h);
    if (have_edid)
        for (int i = 0; i < monitor.count; i++)
            add_gpu_mode(out, &n, max, monitor.modes[i].width, monitor.modes[i].height);
    for (unsigned i = 0; i < sizeof common_modes / sizeof common_modes[0]; i++)
        add_gpu_mode(out, &n, max, common_modes[i].width, common_modes[i].height);
    for (int i = 1; i < n; i++)             /* by size: an insertion sort */
        for (int k = i; k > 0 && (uint32_t)out[k].width * out[k].height <
                                  (uint32_t)out[k - 1].width * out[k - 1].height; k--) {
            struct gpu_mode t = out[k];
            out[k] = out[k - 1];
            out[k - 1] = t;
        }
    return n;
}

/* Where a w x h picture goes on the native screen: as large as it can be
   with its shape kept, in the middle. The panel fitter wants the bars on
   both sides equal, and no bar of one pixel at the left (PRM, PF_WIN_POS);
   a bar that thin is no use to anyone, so then it fills the screen. */
static void scaler_window(uint32_t w, uint32_t h, uint32_t *x, uint32_t *y, uint32_t *ww, uint32_t *wh)
{
    if ((uint64_t)w * native_h >= (uint64_t)h * native_w) {        /* wider: bars above and below */
        *ww = native_w;
        *wh = (uint32_t)(((uint64_t)h * native_w + w / 2) / w);
    } else {                                                        /* narrower: bars at the sides */
        *wh = native_h;
        *ww = (uint32_t)(((uint64_t)w * native_h + h / 2) / h);
    }
    if (*ww + 3 >= native_w)
        *ww = native_w;
    if (*wh + 3 >= native_h)
        *wh = native_h;
    *ww += (native_w - *ww) & 1;        /* up: never smaller than the picture */
    *wh += (native_h - *wh) & 1;
    *x = (native_w - *ww) / 2;
    *y = (native_h - *wh) / 2;
}

/* Where in a source pixel the scaler starts (i915's skl_scaler_calc_phase):
   the scale is source / window in 16.16; the phase, from -0.5, in 2.13. */
static uint32_t scaler_phase(uint32_t from, uint32_t to)
{
    int phase = (int)(((uint64_t)from << 16) / to / 2) - 0x8000;
    return phase < 0 ? ((uint32_t)(0x10000 + phase) >> 2 & PS_PHASE_MASK)
                     : ((uint32_t)phase >> 2 & PS_PHASE_MASK) | PS_PHASE_TRIP;
}

/* The scaler off (i915's skl_detach_scaler, ilk_pfit_disable). */
static void scaler_off(void)
{
    wr(classic() ? INTEL_PF_CTL(pipe) : INTEL_PS_CTRL(pipe, scaler), 0);
    wr(classic() ? INTEL_PF_WIN_POS(pipe) : INTEL_PS_WIN_POS(pipe, scaler), 0);
    wr(classic() ? INTEL_PF_WIN_SZ(pipe) : INTEL_PS_WIN_SZ(pipe, scaler), 0);
}

/* Stretch a w x h picture to its window (i915's skl_pfit_enable: bound to
   the pipe, the default filter; ilk_pfit_enable). The size arms it. */
static void scaler_stretch(uint32_t w, uint32_t h)
{
    uint32_t x, y, ww, wh;
    scaler_window(w, h, &x, &y, &ww, &wh);
    if (classic()) {
        wr(INTEL_PF_CTL(pipe), PF_ENABLE | PF_FILTER_MED_3X3 |
                               (chip->display == 7 ? PF_PIPE_SEL_HSW(pipe) : 0));
        wr(INTEL_PF_WIN_POS(pipe), x << 16 | y);
        wr(INTEL_PF_WIN_SZ(pipe), ww << 16 | wh);
        return;
    }
    wr(INTEL_PS_CTRL(pipe, scaler), PS_SCALER_EN);
    wr(INTEL_PS_VPHASE(pipe, scaler), scaler_phase(h, wh));
    wr(INTEL_PS_HPHASE(pipe, scaler), scaler_phase(w, ww));
    wr(INTEL_PS_WIN_POS(pipe, scaler), x << 16 | y);
    wr(INTEL_PS_WIN_SZ(pipe, scaler), ww << 16 | wh);
}

/* The scaler, the pipe's source and the plane take their new values at the
   end of a frame, each by itself: the hardware does not keep them together
   (PRM, PS_CTRL). So write them in the upper half of a frame, with
   milliseconds to spare. A counter that stands still does not stop us. */
static void wait_for_frame(void)
{
    for (int n = 0; n < POLL_READS; n++)
        if (SCANLINE(rd(INTEL_PIPE_SCANLINE(pipe))) < native_h / 2)
            return;
}

static int intel_set_mode(uint32_t w, uint32_t h)
{
    if (!mode_fits(w, h))
        return -1;
    uint32_t pitch = mode_pitch(w);
    wait_for_frame();
    if (w != native_w || h != native_h)
        scaler_stretch(w, h);
    else if (scaler >= 0)
        scaler_off();                   /* the picture is the screen */
    wr(INTEL_PIPESRC(pipe), (w - 1) << 16 | (h - 1));
    wr(INTEL_PLANE_STRIDE(pipe), classic() ? pitch : pitch / 64);
    if (!classic())                     /* the older plane fills PIPESRC */
        wr(INTEL_PLANE_SIZE(pipe), (h - 1) << 16 | (w - 1));
    wr(INTEL_PLANE_SURF(pipe), surface);   /* last: the plane takes it all at the next frame */

    width = w;
    height = h;
    pitch_pixels = pitch / 4;
    sys_display_geometry(w, h, pitch);      /* a panic is drawn to fit */
    return 0;
}

static uint32_t intel_width(void)
{
    return width;
}

static uint32_t intel_height(void)
{
    return height;
}

/* The plane scans the framebuffer out by itself: drawing is copying. */
static void intel_present(const uint32_t *image, uint32_t stride, int x, int y, int w, int h)
{
    for (int row = 0; row < h; row++)
        gpu_copy_pixels(screen + (uint64_t)(y + row) * pitch_pixels + x,
                        image + (uint64_t)(y + row) * stride + x, (uint64_t)w);
}

/* ------------------------------------------------------------------------ */
/* The hardware cursor                                                      */
/* ------------------------------------------------------------------------ */

/* GTT entries: 64 bits each; Haswell's are 32. */
static uint32_t pte_offset(uint32_t gfx)
{
    return chip->display == 7 ? INTEL_GGTT_OFFSET_HSW + gfx / 4096 * 4
                              : INTEL_GGTT_OFFSET + gfx / 4096 * 8;
}

static void pte_map(uint32_t gfx, uint64_t phys)
{
    if (chip->display == 7) {
        wr(pte_offset(gfx), GGTT_PTE_HSW(phys));
        return;
    }
    uint64_t pte = (phys & GGTT_PTE_ADDR_MASK) | GGTT_PTE_PRESENT;
    wr(pte_offset(gfx) + 4, (uint32_t)(pte >> 32));
    wr(pte_offset(gfx), (uint32_t)pte);         /* the present bit last */
}

static void pte_clear(uint32_t gfx)
{
    wr(pte_offset(gfx), 0);
    if (chip->display != 7)
        wr(pte_offset(gfx) + 4, 0);
}

static int pte_free(uint32_t gfx)
{
    return rd(pte_offset(gfx)) == 0 && (chip->display == 7 || rd(pte_offset(gfx) + 4) == 0);
}

/* The entries changed: the chips up to Comet Lake must be told (i915's
   gen8_ggtt_invalidate); reading it back waits for the write. */
static void gtt_flush(void)
{
    if (chip->display <= 9 && chip->pins != PINS_BXT) {
        wr(INTEL_GFX_FLSH_CNTL, GFX_FLSH_CNTL_EN);
        (void)rd(INTEL_GFX_FLSH_CNTL);
    }
}

static int cursor_refuse(const char *why)
{
    char line[160];
    rat_snprintf(line, sizeof line, "%s: the pointer is drawn in software\n", why);
    say(line);
    cursor_state = -1;
    return -1;
}

/* Did the firmware leave the cursor a display buffer and watermarks? */
static int cursor_has_buffer(void)
{
    char line[160];
    if (classic()) {
        /* The buffers are fixed; the watermarks in use must count it. */
        uint32_t wm = rd(INTEL_WM0_PIPE(pipe));
        int ok = WM_CURSOR(wm) != 0;
        for (int n = 0; n < 3; n++) {
            uint32_t lp = rd(INTEL_WM_LP(n));
            if ((lp & WM_LP_EN) && WM_CURSOR(lp) == 0)
                ok = 0;
        }
        rat_snprintf(line, sizeof line, "cursor: WM0_PIPE %08x, WM1_LP %08x\n", wm,
                     rd(INTEL_WM_LP(0)));
        say(line);
        return ok;
    }
    uint32_t cfg = rd(INTEL_CUR_BUF_CFG(pipe)), wm = rd(INTEL_CUR_WM0(pipe));
    rat_snprintf(line, sizeof line, "cursor: CUR_BUF_CFG %08x, CUR_WM0 %08x\n", cfg, wm);
    say(line);
    return cfg != 0 && BUF_END(cfg) >= BUF_START(cfg) && BUF_END(cfg) - BUF_START(cfg) + 1 >= 8 &&
           (wm & WM_EN) && WM_BLOCKS(wm) <= BUF_END(cfg) - BUF_START(cfg) + 1;
}

/* CURCNTR for a shown cursor. Up to display 10 it goes through the pipe's
   gamma and colour correction if the plane does, or their colours differ. */
static uint32_t cursor_control(void)
{
    uint32_t ctl = rd(INTEL_PLANE_CTL(pipe)), gamma = 0, csc = 0;
    if (classic()) {
        gamma = ctl & DSP_PIPE_GAMMA;
        csc = ctl & DSP_PIPE_CSC;
    } else if (chip->display == 9) {
        gamma = ctl & PLANE_CTL_PIPE_GAMMA;
        csc = ctl & PLANE_CTL_PIPE_CSC;
    } else if (chip->display == 10) {
        ctl = rd(INTEL_PLANE_COLOR_CTL(pipe));
        gamma = ctl & PLANE_COLOR_PIPE_GAMMA;
        csc = ctl & PLANE_COLOR_PIPE_CSC;
    }
    return CURSOR_MODE_64_ARGB | (gamma ? CURSOR_PIPE_GAMMA : 0) | (csc ? CURSOR_PIPE_CSC : 0) |
           (chip->display == 13 ? CURSOR_ARB_SLOTS_1 : 0);
}

/* Once: check the firmware's set-up, get memory, map it, prove the map. */
static int cursor_setup(void)
{
    char line[160];
    if (!cursor_has_buffer())
        return cursor_refuse("the firmware gave the cursor no display buffer");

    struct rat_dma dma;
    if (sys_dma_alloc(CURSOR_BYTES, &dma) != 0 || dma.size < CURSOR_BYTES)
        return cursor_refuse("no memory for the cursor");
    cursor_mem = (uint32_t *)dma.vaddr;
    /* We write it uncached, and the display reads memory, not the caches:
       what the kernel's clearing left in them must not land there later. */
    for (uint32_t i = 0; i < CURSOR_BYTES; i += 64)
        __asm__ volatile("clflush %0" : "+m"(*((volatile char *)cursor_mem + i)));
    __asm__ volatile("mfence");

    /* Six unused GTT entries at a 64 KiB-aligned address, near the top of
       the aperture and above the picture's surface. */
    uint64_t lowest = aperture_size > (16u << 20) ? aperture_size - (16u << 20) : 0;
    uint64_t above = ((uint64_t)surface + surface_bytes + 0xFFFF) & ~(uint64_t)0xFFFF;
    if (lowest < above)
        lowest = above;
    int found = 0;
    for (uint64_t a = (aperture_size - 0x10000) & ~(uint64_t)0xFFFF; a >= lowest && a + 0x10000 <= aperture_size;
         a -= 0x10000) {
        int free_here = 1;
        for (uint32_t i = 0; i < CURSOR_MAPPED; i += 4096)
            if (!pte_free((uint32_t)a + i))
                free_here = 0;
        if (free_here) {
            cursor_gfx = (uint32_t)a;
            found = 1;
            break;
        }
        if (a < 0x10000)
            break;
    }
    if (!found)
        return cursor_refuse("no unused GTT entries for the cursor");
    for (uint32_t i = 0; i < CURSOR_MAPPED; i += 4096)
        pte_map(cursor_gfx + i, dma.paddr + i % CURSOR_BYTES);
    gtt_flush();

    /* The proof: a pattern in our pages, read back through the aperture. */
    for (int i = 0; i < CURSOR_SIZE * CURSOR_SIZE; i++)
        cursor_mem[i] = 0xC0DE0000u ^ (uint32_t)i;
    for (int i = 0; i < CURSOR_SIZE * CURSOR_SIZE; i += 255)
        if (ap_read((uint64_t)cursor_gfx + (uint64_t)i * 4) != (0xC0DE0000u ^ (uint32_t)i)) {
            for (uint32_t k = 0; k < CURSOR_MAPPED; k += 4096)
                pte_clear(cursor_gfx + k);
            gtt_flush();
            return cursor_refuse("the cursor's GTT mapping did not read back");
        }

    cursor_ctl = cursor_control();
    rat_snprintf(line, sizeof line, "hardware cursor at graphics address %08x\n", cursor_gfx);
    say(line);
    cursor_state = 1;
    return 0;
}

/* CURPOS: sign and magnitude, y in the top half. */
static uint32_t cursor_pos(int x, int y)
{
    uint32_t v = 0;
    if (x < 0) {
        v |= CURPOS_X_SIGN;
        x = -x;
    }
    if (y < 0) {
        v |= CURPOS_Y_SIGN;
        y = -y;
    }
    return v | ((uint32_t)y & 0x7FFF) << 16 | ((uint32_t)x & 0x7FFF);
}

/* Show or hide it at x, y. CURBASE last, which takes the update; CURCNTR
   first, as on some chips CURPOS alone takes effect at once (i915). */
static void cursor_program(int x, int y, int visible)
{
    if (visible != cursor_shown)
        wr(INTEL_CURCNTR(pipe), visible ? cursor_ctl : 0);
    wr(INTEL_CURPOS(pipe), cursor_pos(x - cursor_hx, y - cursor_hy));
    wr(INTEL_CURBASE(pipe), cursor_gfx);
    cursor_shown = visible;
}

static int intel_cursor_image(const uint32_t *argb, int w, int h, int hx, int hy)
{
    if (w > CURSOR_SIZE || h > CURSOR_SIZE || w <= 0 || h <= 0)
        return -1;
    if (cursor_state == 0)
        cursor_setup();
    if (cursor_state != 1)
        return -1;
    for (int y = 0; y < CURSOR_SIZE; y++)
        for (int x = 0; x < CURSOR_SIZE; x++)
            cursor_mem[y * CURSOR_SIZE + x] = (x < w && y < h) ? argb[y * w + x] : 0;
    cursor_hx = hx;
    cursor_hy = hy;
    return 0;
}

static void intel_cursor_move(int x, int y, int visible)
{
    if (cursor_state == 1)
        cursor_program(x, y, visible);
}

const struct gpu_backend gpu_intel = {
    .name = "intel",
    .probe = intel_probe,
    .init = intel_init,
    .width = intel_width,
    .height = intel_height,
    .present = intel_present,
    .modes = intel_modes,
    .set_mode = intel_set_mode,
    .cursor_image = intel_cursor_image,
    .cursor_move = intel_cursor_move,
};
