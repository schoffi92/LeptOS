/*
 * intel-check: the Intel display backend (src/user/programs/display/intel.c)
 * and the EDID parser (src/user/lib/edid.c) on the build machine, against
 * fake registers. There is no Intel machine to try it on yet, and no
 * virtual machine emulates Intel graphics, so each "machine" here is a
 * register file as a firmware would leave it, with a monitor that answers
 * on GMBUS or DP AUX, and the checks say what the backend must make of it.
 *
 * The EDIDs are built here to the VESA layout, not dumped from real
 * monitors.
 *
 *   make intel-check     (prints each check; exits 1 if any fails)
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define INTEL_HOST_MMIO
#include "../../src/user/programs/display/intel.c"
#include "../../src/user/lib/edid.c"

/* ------------------------------------------------------------------------ */
/* EDIDs                                                                    */
/* ------------------------------------------------------------------------ */

struct edid_spec {
    const char *vendor, *name;
    uint16_t product;
    uint16_t w, h, clock_10khz, hblank, vblank, w_mm, h_mm;
    uint8_t std[16];                    /* standard timing pairs; 0 = unused */
    uint8_t est[3];                     /* established timing bytes */
};

static void build_edid(uint8_t *b, const struct edid_spec *s)
{
    static const uint8_t header[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    memset(b, 0, EDID_BLOCK);
    memcpy(b, header, 8);
    uint16_t id = (uint16_t)((s->vendor[0] - 'A' + 1) << 10 | (s->vendor[1] - 'A' + 1) << 5 |
                             (s->vendor[2] - 'A' + 1));
    b[8] = (uint8_t)(id >> 8);
    b[9] = (uint8_t)id;
    b[10] = (uint8_t)s->product;
    b[11] = (uint8_t)(s->product >> 8);
    b[18] = 1;
    b[19] = 4;
    memcpy(b + 35, s->est, 3);
    for (int i = 0; i < 8; i++) {
        b[38 + i * 2] = s->std[i * 2] ? s->std[i * 2] : 1;
        b[39 + i * 2] = s->std[i * 2] ? s->std[i * 2 + 1] : 1;
    }
    uint8_t *d = b + 54;                /* the preferred timing */
    d[0] = (uint8_t)s->clock_10khz;
    d[1] = (uint8_t)(s->clock_10khz >> 8);
    d[2] = (uint8_t)s->w;
    d[3] = (uint8_t)s->hblank;
    d[4] = (uint8_t)((s->w >> 8) << 4 | (s->hblank >> 8));
    d[5] = (uint8_t)s->h;
    d[6] = (uint8_t)s->vblank;
    d[7] = (uint8_t)((s->h >> 8) << 4 | (s->vblank >> 8));
    d[12] = (uint8_t)s->w_mm;
    d[13] = (uint8_t)s->h_mm;
    d[14] = (uint8_t)((s->w_mm >> 8) << 4 | (s->h_mm >> 8));
    d[17] = 0x1E;                       /* digital separate sync, progressive */
    if (s->name) {                      /* descriptor 2: the name */
        d = b + 72;
        d[3] = 0xFC;
        int n = (int)strlen(s->name);
        for (int i = 0; i < 13; i++)
            d[5 + i] = i < n ? (uint8_t)s->name[i] : (i == n ? 0x0A : 0x20);
    }
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++)
        sum = (uint8_t)(sum + b[i]);
    b[127] = (uint8_t)(0x100 - sum);
}

/* A laptop's 14" panel: no name, the native mode only. */
static const struct edid_spec panel = {"BOE", 0, 0x0974, 1920, 1080, 13850, 160, 31, 309, 174,
                                       {0}, {0}};
/* A 27" 1440p desktop monitor listing more modes: 1920x1080 16:9,
   1680x1050 16:10, 1280x1024 5:4; established 640x480, 800x600, 1024x768. */
static const struct edid_spec monitor1440 = {"DEL", "DELL U2719D", 0xD0A3, 2560, 1440, 24150, 160, 41,
                                             597, 336,
                                             {209, 0xC0, 179, 0x00, 129, 0x80}, {0x21, 0x08, 0}};
/* A 1080p HDMI television; its standard timings repeat the native mode. */
static const struct edid_spec tv = {"SAM", "SAMSUNG", 0x0F99, 1920, 1080, 14850, 280, 45, 1600, 900,
                                    {209, 0xC0, 129, 0x80}, {0x21, 0x08, 0}};

/* ------------------------------------------------------------------------ */
/* The fake machine                                                         */
/* ------------------------------------------------------------------------ */

#define REG_SPACE 0x1000000                     /* BAR0: registers, then the GTT at 8 MiB */
static uint32_t regs[REG_SPACE / 4];
static int writes;                              /* register writes seen */
static int other_writes;                        /* ... not to GMBUS or AUX */
static uint32_t last_write;                     /* the last of those */
static uint32_t geo_w, geo_h, geo_pitch;        /* SYS_DISPLAY_GEOMETRY */

long intel_host_geometry(uint32_t width, uint32_t height, uint32_t pitch)
{
    geo_w = width;
    geo_h = height;
    geo_pitch = pitch;
    return 0;
}
static char log_text[8192];

/* The monitor. */
enum { NONE, ON_DP, ON_HDMI };
static int mon_kind, mon_port, mon_pin, mon_defers;
static uint8_t mon_edid[EDID_BLOCK];

/* GMBUS state. */
static int gm_pin, gm_nak, gm_left, gm_pos, gm_active;
static int gm_gated;                            /* a transfer ran with its clock gated */
static int gate_writes;

static int gate_held(void)
{
    if (chip->pins == PINS_BXT)
        return (regs[INTEL_CLKGATE_DIS_4 / 4] & BXT_GMBUS_GATING_DIS) != 0;
    if (chip->pins == PINS_SPT || chip->pins == PINS_CNP)
        return (regs[INTEL_SOUTH_DSPCLK_GATE / 4] & PCH_GMBUS_GATING_DIS) != 0;
    if (device_id >> 8 == 0x0A || device_id == 0x1616 || device_id == 0x1626)   /* U */
        return (regs[INTEL_SOUTH_DSPCLK_GATE / 4] & PCH_LP_PARTITION_ON) != 0;
    return 1;
}
/* AUX state: the I2C offset. */
static int aux_offset;

/* The AUX channel a register belongs to; Haswell's and Broadwell's B..D
   are in the PCH. The divider the channel needs there (0: any). */
static uint32_t aux_half;
static uint32_t mon_divider;
static int mon_errors;

static int is_aux(uint32_t offset)
{
    if (offset >= 0x64110 + INTEL_AUX_PCH && offset < 0x64400 + INTEL_AUX_PCH)
        offset -= INTEL_AUX_PCH;
    return offset >= 0x64010 && offset < 0x64900 && (offset & 0xFF) >= 0x10 && (offset & 0xFF) < 0x28;
}

/* The cursor's DMA pages, and the aperture as the GTT maps it. */
#define DMA_PHYS dma_phys
static uint64_t dma_phys = 0x12345000ull;
static uint32_t dma_buf[4096];
static int gtt_broken;                          /* the aperture ignores the GTT */

long intel_host_dma_alloc(uint64_t size, struct rat_dma *result)
{
    if (size > sizeof dma_buf)
        return -1;
    memset(dma_buf, 0, sizeof dma_buf);
    result->size = sizeof dma_buf;
    result->vaddr = (uint64_t)(uintptr_t)dma_buf;
    result->paddr = DMA_PHYS;
    return 0;
}

static int gtt_flushed;                         /* since the last entry was written */

static uint64_t pte_at(uint32_t gfx)
{
    if (chip->display == 7) {                   /* 32 bits: the address's top in 10:4 */
        uint32_t e = regs[(INTEL_GGTT_OFFSET_HSW + gfx / 4096 * 4) / 4];
        return (e & 0xFFFFF000u) | (uint64_t)(e & 0x7F0) << 28 | (e & 1);
    }
    uint32_t o = INTEL_GGTT_OFFSET + gfx / 4096 * 8;
    return (uint64_t)regs[o / 4 + 1] << 32 | regs[o / 4];
}

uint32_t intel_host_aperture_read(uint64_t offset)
{
    uint64_t pte = pte_at((uint32_t)offset);
    if (gtt_broken || !(pte & GGTT_PTE_PRESENT))
        return 0xFFFFFFFF;
    uint64_t phys = (pte & GGTT_PTE_ADDR_MASK) + offset % 4096;
    if (phys >= DMA_PHYS && phys < DMA_PHYS + sizeof dma_buf)
        return dma_buf[(phys - DMA_PHYS) / 4];
    return 0;
}

/* The beam: scan_line moves on by 100 each time it is read, if it started
   anywhere; mode registers must not be written in a frame's lower half. */
static uint32_t scan_line, scan_reads;

uint32_t intel_host_read(uint32_t offset)
{
    if (scan_line && offset == (uint32_t)INTEL_PIPE_SCANLINE(pipe)) {
        scan_reads++;
        scan_line = (scan_line + 100) % 1125;
        return 0x80000000u | scan_line;         /* the field bit is not the line's */
    }
    if (offset % 4 || offset >= REG_SPACE) {
        fprintf(stderr, "read outside the fake registers: %#x\n", offset);
        exit(2);
    }
    if (offset == INTEL_GMBUS2) {
        if (gm_nak)
            return GMBUS_SATOER | GMBUS_ACTIVE;
        if (!gm_active)
            return 0;
        return GMBUS_ACTIVE | (gm_left > 0 ? GMBUS_HW_RDY : GMBUS_HW_WAIT_PHASE);
    }
    if (offset == INTEL_GMBUS3 && gm_active && gm_left > 0) {
        uint32_t w = 0;
        for (int k = 0; k < 4; k++)
            w |= (uint32_t)mon_edid[(gm_pos + k) % EDID_BLOCK] << (8 * k);
        gm_pos += 4;
        gm_left -= 4;
        return w;
    }
    return regs[offset / 4];
}

/* The monitor answers one AUX message on channel `port`. */
static void aux_message(int port, uint32_t ctl)
{
    uint8_t req[20], reply[20];
    int size = (int)AUX_MESSAGE_SIZE_OF(ctl), n = 0;
    for (int i = 0; i < size; i++)
        req[i] = (uint8_t)(regs[(INTEL_AUX_DATA(port, i / 4) + aux_half) / 4] >> (24 - 8 * (i % 4)));
    if (mon_kind != ON_DP || port != mon_port || size < 3 || req[2] != DDC_ADDRESS ||
        aux_half != (chip->display < 9 && port > 0 ? INTEL_AUX_PCH : 0) ||
        (mon_divider && (ctl & 0x7FF) != mon_divider)) {
        regs[(INTEL_AUX_CTL(port) + aux_half) / 4] = AUX_DONE | AUX_TIME_OUT_ERROR;
        return;
    }
    if (aux_half && !gate_held())
        gm_gated = 1;
    if (mon_errors > 0) {                       /* a garbled reply */
        mon_errors--;
        regs[(INTEL_AUX_CTL(port) + aux_half) / 4] = AUX_DONE | AUX_RECEIVE_ERROR;
        return;
    }
    int cmd = req[0] >> 4;
    if (size == 3) {                            /* address only */
        reply[n++] = 0;
    } else if ((cmd & ~AUX_I2C_MOT) == AUX_I2C_WRITE) {
        aux_offset = req[4];
        reply[n++] = 0;
    } else if (mon_defers > 0) {                /* "not yet" */
        mon_defers--;
        reply[n++] = 0x80;                      /* I2C defer */
    } else {
        int len = req[3] + 1;
        reply[n++] = 0;
        for (int i = 0; i < len && n < 20; i++)
            reply[n++] = mon_edid[aux_offset++ % EDID_BLOCK];
    }
    for (int i = 0; i < 5; i++) {
        uint32_t w = 0;
        for (int k = 0; k < 4; k++)
            if (i * 4 + k < n)
                w |= (uint32_t)reply[i * 4 + k] << (24 - 8 * k);
        regs[(INTEL_AUX_DATA(port, i) + aux_half) / 4] = w;
    }
    regs[(INTEL_AUX_CTL(port) + aux_half) / 4] = AUX_DONE | AUX_MESSAGE_SIZE(n);
}

void intel_host_write(uint32_t offset, uint32_t value)
{
    if (offset % 4 || offset >= REG_SPACE) {
        fprintf(stderr, "write outside the fake registers: %#x\n", offset);
        exit(2);
    }
    writes++;
    if (offset == INTEL_GMBUS0) {
        gm_pin = (int)(value & 0xFF);
        return;
    }
    if (offset == INTEL_GMBUS1) {
        if (value & GMBUS_SW_CLR_INT) {
            gm_nak = gm_active = 0;
        } else if ((value & GMBUS_SW_RDY) && (value & GMBUS_CYCLE_STOP)) {
            gm_active = 0;
        } else if (value & GMBUS_SW_RDY) {
            int addr = (int)(value >> 1 & 0x7F);
            if (mon_kind == ON_HDMI && gm_pin == mon_pin && addr == DDC_ADDRESS) {
                gm_active = 1;
                gm_pos = (int)(value >> 8 & 0xFF);
                gm_left = (int)(value >> 16 & 0x1FF);
                gm_gated = !gate_held();
            } else {
                gm_nak = 1;
            }
        }
        return;
    }
    if (offset == INTEL_GMBUS4)
        return;
    if (is_aux(offset)) {
        aux_half = offset >= INTEL_AUX_PCH ? INTEL_AUX_PCH : 0;
        int port = (int)((offset - aux_half - 0x64010) / 0x100);
        if (offset == (uint32_t)INTEL_AUX_CTL(port) + aux_half) {
            if (value & AUX_SEND_BUSY)
                aux_message(port, value);
            else
                regs[offset / 4] = 0;           /* status cleared */
        } else {
            regs[offset / 4] = value;
        }
        return;
    }
    regs[offset / 4] = value;
    if (offset == INTEL_SOUTH_DSPCLK_GATE || offset == INTEL_CLKGATE_DIS_4) {
        gate_writes++;
        return;
    }
    if (offset == INTEL_GFX_FLSH_CNTL)
        gtt_flushed = value == GFX_FLSH_CNTL_EN;
    else if (offset >= (chip->display == 7 ? INTEL_GGTT_OFFSET_HSW : INTEL_GGTT_OFFSET))
        gtt_flushed = 0;
    other_writes++;
    last_write = offset;
}

void print(const char *s)
{
    strncat(log_text, s, sizeof log_text - strlen(log_text) - 1);
}

static struct display_boot boot;
static uint32_t framebuffer[2560 * 1440];      /* stands in for fb_addr */

#define APERTURE 0x4000000000ull
#define WIN_MODES_MAX_CHECK 32

/* A machine whose firmware lit transcoder/pipe p at w x h, with its plane
   1 reading a linear XRGB surface at graphics address surf, and GRUB
   reporting that surface as its framebuffer. No monitor answers yet. */
static void machine(uint16_t device, int p, uint32_t w, uint32_t h, uint32_t surf)
{
    memset(regs, 0, sizeof regs);
    memset(&boot, 0, sizeof boot);
    writes = other_writes = 0;
    geo_w = geo_h = geo_pitch = 0;
    log_text[0] = 0;
    mon_kind = NONE;
    mon_defers = 0;
    gm_pin = gm_nak = gm_left = gm_pos = gm_active = 0;
    gtt_broken = gtt_flushed = 0;
    gm_gated = gate_writes = 0;
    mon_divider = aux_half = 0;
    mon_errors = 0;
    scan_line = scan_reads = 0;
    dma_phys = 0x12345000ull;
    chip = find_chip(device);

    boot.version = DISPLAY_BOOT_VERSION;
    boot.pci_vendor = 0x8086;
    boot.pci_device = device;
    boot.pci_class = 0x03;
    boot.bar[0] = (struct display_bar){.kind = DISPLAY_BAR_MEM, .phys = 0x6000000000ull,
                                       .size = 16 << 20, .addr = DISPLAY_BAR_ADDRESS(0)};
    boot.bar[2] = (struct display_bar){.kind = DISPLAY_BAR_MEM, .prefetch = 1, .phys = APERTURE,
                                       .size = 256 << 20, .addr = DISPLAY_BAR_ADDRESS(2)};
    boot.fb_width = w;
    boot.fb_height = h;
    boot.fb_pitch = w * 4;
    boot.fb_phys = APERTURE + surf;
    boot.fb_addr = (uint64_t)(uintptr_t)framebuffer;

    regs[INTEL_PWR_WELL_CTL2 / 4] = PWR_WELL_REQ(1) | PWR_WELL_STATE(1) | PWR_WELL_REQ(2) |
                                    PWR_WELL_STATE(2);
    regs[INTEL_TRANSCONF(p) / 4] = TRANSCONF_ENABLE | TRANSCONF_STATE;
    regs[INTEL_TRANS_HTOTAL(p) / 4] = (w + 280 - 1) << 16 | (w - 1);
    regs[INTEL_TRANS_VTOTAL(p) / 4] = (h + 45 - 1) << 16 | (h - 1);
    regs[INTEL_PIPESRC(p) / 4] = (w - 1) << 16 | (h - 1);
    regs[INTEL_PLANE_CTL(p) / 4] = PLANE_CTL_ENABLE | PLANE_CTL_FORMAT_XRGB8888;
    regs[INTEL_PLANE_STRIDE(p) / 4] = w * 4 / 64;
    regs[INTEL_PLANE_SIZE(p) / 4] = (h - 1) << 16 | (w - 1);
    regs[INTEL_PLANE_SURF(p) / 4] = surf;
}

/* The same, on display 7 to 10: transcoder `tr` (a pipe's own, or EDP fed
   by pipe p); on Haswell and Broadwell with the older plane. */
static void older(uint16_t device, int tr, int p, uint32_t w, uint32_t h, uint32_t surf)
{
    machine(device, p, w, h, surf);
    if (tr != p) {
        static const uint32_t regs_of[] = {0x70008, 0x60000, 0x6000C};
        for (int i = 0; i < 3; i++) {
            uint32_t from = regs_of[i] + (uint32_t)p * 0x1000, to = regs_of[i] + 0xF000;
            regs[to / 4] = regs[from / 4];
            regs[from / 4] = 0;
        }
    }
    regs[INTEL_PWR_WELL_CTL2 / 4] = 0;
    regs[INTEL_PWR_WELL_CTL1 / 4] = 0xF0000000;         /* 14 and 15, asked for and on */
    if (chip->display < 9) {
        regs[INTEL_PLANE_CTL(p) / 4] = DSP_ENABLE | DSP_FORMAT_XRGB8888;
        regs[INTEL_PLANE_STRIDE(p) / 4] = w * 4;        /* bytes */
        regs[INTEL_PLANE_SIZE(p) / 4] = 0;
    }
    if (chip->display == 7)
        boot.bar[0].size = 4 << 20;
}

/* Its port, in display 7 to 10's bits. input: how EDP is fed. */
static void older_port(int tr, int port, int mode, int input, int pin, const struct edid_spec *spec)
{
    regs[(0x60400 + tr * 0x1000) / 4] = DDI_FUNC_ENABLE | (uint32_t)port << 28 |
                                       (uint32_t)mode << 24 | (uint32_t)input << 12;
    if (!spec)
        return;
    build_edid(mon_edid, spec);
    mon_kind = mode == DDI_MODE_DP_SST || mode == DDI_MODE_DP_MST ? ON_DP : ON_HDMI;
    mon_port = port;
    mon_pin = pin;
}

/* Transcoder p drives `port` in `mode`; the monitor there answers with
   spec's EDID: on the port's AUX channel (DP), or on GMBUS pin `pin`. */
static void connect(int p, int port, int mode, int pin, const struct edid_spec *spec)
{
    regs[INTEL_TRANS_DDI_FUNC_CTL(p) / 4] = DDI_FUNC_ENABLE | (uint32_t)(port + 1) << 27 |
                                           (uint32_t)mode << 24;
    if (!spec)
        return;
    build_edid(mon_edid, spec);
    mon_kind = (mode == DDI_MODE_DP_SST || mode == DDI_MODE_DP_MST) ? ON_DP : ON_HDMI;
    mon_port = port;
    mon_pin = pin;
}

/* ------------------------------------------------------------------------ */
/* Checks                                                                   */
/* ------------------------------------------------------------------------ */

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        failures++;
        printf("---- the backend's log:\n%s----\n", log_text);
    }
}

static int logged(const char *s)
{
    return strstr(log_text, s) != 0;
}

/* The machine must be refused, with this reason, and nothing written. */
static void refused(const char *what, const char *reason)
{
    int r = gpu_intel.probe(&boot) ? gpu_intel.init(&boot) : -1;
    char line[200];
    snprintf(line, sizeof line, "%s: left to fb (%s)", what, reason);
    check(r != 0 && logged(reason) && writes == 0, line);
}

static int has(const struct edid_info *e, int w, int h)
{
    for (int i = 0; i < e->count; i++)
        if (e->modes[i].width == w && e->modes[i].height == h)
            return 1;
    return 0;
}

static void edid_checks(void)
{
    uint8_t b[EDID_BLOCK];
    struct edid_info e;

    build_edid(b, &panel);
    check(edid_parse(b, sizeof b, &e) == EDID_OK && !strcmp(e.vendor, "BOE") && e.product == 0x0974 &&
          e.name[0] == 0, "EDID: a laptop panel: BOE 0974, no name");
    check(e.preferred.width == 1920 && e.preferred.height == 1080 && e.preferred.refresh == 60 &&
          e.width_mm == 309 && e.height_mm == 174 && e.count == 1,
          "EDID: the panel's one mode, 1920x1080 at 60 Hz, 309x174 mm");

    build_edid(b, &monitor1440);
    check(edid_parse(b, sizeof b, &e) == EDID_OK && !strcmp(e.vendor, "DEL") && b[8] == 0x10 &&
          b[9] == 0xAC && !strcmp(e.name, "DELL U2719D"),
          "EDID: DEL is 10AC (Dell's real id), the name descriptor read");
    check(e.preferred.width == 2560 && e.preferred.height == 1440 && e.preferred.refresh == 60 &&
          e.modes[0].width == 2560, "EDID: the preferred mode is first, 2560x1440 at 60 Hz");
    check(e.count == 7 && has(&e, 1920, 1080) && has(&e, 1680, 1050) && has(&e, 1280, 1024) &&
          has(&e, 640, 480) && has(&e, 800, 600) && has(&e, 1024, 768),
          "EDID: standard (16:9, 16:10, 5:4) and established timings, 7 modes");

    build_edid(b, &tv);
    check(edid_parse(b, sizeof b, &e) == EDID_OK && e.count == 5 && e.preferred.refresh == 60,
          "EDID: a mode listed twice is kept once (the TV: 5 modes, not 6)");

    build_edid(b, &tv);
    b[60] ^= 1;
    check(edid_parse(b, sizeof b, &e) == EDID_BAD_CHECKSUM, "EDID: a changed byte fails the checksum");
    build_edid(b, &tv);
    b[0] = 1;
    check(edid_parse(b, sizeof b, &e) == EDID_BAD_HEADER, "EDID: a bad header is refused");
    check(edid_parse(b, 100, &e) == EDID_SHORT, "EDID: a short block is refused");
}

static int offers(int w, int h)
{
    struct gpu_mode m[WIN_MODES_MAX_CHECK];
    int n = gpu_intel.modes(m, WIN_MODES_MAX_CHECK);
    for (int i = 0; i < n; i++)
        if (m[i].width == w && m[i].height == h)
            return 1;
    return 0;
}

/* i915's skl_scaler_calc_phase(1, scale, false), written out again. */
static uint32_t phase(uint32_t from, uint32_t to)
{
    int64_t v = -0x8000 + ((int64_t)from * 65536 / to) / 2;
    uint32_t trip = v >= 0;
    if (v < 0)
        v += 0x10000;
    return ((uint32_t)(v / 4) & ~1u) | trip;
}

/* After set_mode(w, h): the registers it must have written. */
static int programmed(int p, int n, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t ww,
                      uint32_t wh, int scaled)
{
    uint32_t pitch = (w * 4 + 63) / 64 * 64;
    return regs[INTEL_PIPESRC(p) / 4] == ((w - 1) << 16 | (h - 1)) &&
           regs[INTEL_PLANE_SIZE(p) / 4] == ((h - 1) << 16 | (w - 1)) &&
           regs[INTEL_PLANE_STRIDE(p) / 4] == pitch / 64 &&
           regs[INTEL_PS_CTRL(p, n) / 4] == (scaled ? PS_SCALER_EN : 0) &&
           (!scaled || (regs[INTEL_PS_VPHASE(p, n) / 4] == phase(h, wh) &&
                        regs[INTEL_PS_HPHASE(p, n) / 4] == phase(w, ww))) &&
           regs[INTEL_PS_WIN_POS(p, n) / 4] == (scaled ? (x << 16 | y) : 0) &&
           regs[INTEL_PS_WIN_SZ(p, n) / 4] == (scaled ? (ww << 16 | wh) : 0) &&
           last_write == (uint32_t)INTEL_PLANE_SURF(p) &&
           geo_w == w && geo_h == h && geo_pitch == pitch &&
           gpu_intel.width() == w && gpu_intel.height() == h;
}

static void mode_checks(void)
{
    char line[200];

    /* The laptop: a 1920x1080 panel, scaled modes up to it. */
    machine(0x9A49, 0, 1920, 1080, 0x200000);
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    gpu_intel.init(&boot);
    struct gpu_mode m[WIN_MODES_MAX_CHECK];
    int n = gpu_intel.modes(m, WIN_MODES_MAX_CHECK);
    int sorted = 1;
    for (int i = 1; i < n; i++)
        if ((uint32_t)m[i].width * m[i].height < (uint32_t)m[i - 1].width * m[i - 1].height)
            sorted = 0;
    snprintf(line, sizeof line, "modes on a 1920x1080 panel: %d, smallest first, up to 1920x1080", n);
    check(n == 12 && sorted && m[n - 1].width == 1920 && offers(1280, 720) && offers(1366, 768) &&
          !offers(1920, 1200) && !offers(2560, 1440), line);

    other_writes = 0;
    check(gpu_intel.set_mode(1280, 720) == 0 &&
          programmed(0, 0, 1280, 720, 0, 0, 1920, 1080, 1) &&
          regs[INTEL_PLANE_SURF(0) / 4] == 0x200000 && other_writes == 9 &&
          regs[INTEL_PS_HPHASE(0, 0) / 4] == 0x3554,
          "1280x720 on 1920x1080: the whole screen (same shape), plane and pipe 1280x720, SURF last");
    check(gpu_intel.set_mode(1024, 768) == 0 &&
          programmed(0, 0, 1024, 768, 240, 0, 1440, 1080, 1),
          "1024x768 on 1920x1080: 1440x1080 in the middle, bars at the sides");
    check(gpu_intel.set_mode(1920, 1080) == 0 &&
          programmed(0, 0, 1920, 1080, 0, 0, 0, 0, 0),
          "back to 1920x1080: the scaler off, the picture the screen again");
    other_writes = 0;
    check(gpu_intel.set_mode(2560, 1440) != 0 && gpu_intel.set_mode(600, 400) != 0 &&
          gpu_intel.set_mode(1023, 768) != 0 && other_writes == 0 && gpu_intel.width() == 1920,
          "larger, smaller than 640x480 and odd-width modes are refused, nothing written");

    /* The present after a mode change uses the new pitch (1280 * 4 = 5120). */
    gpu_intel.set_mode(1280, 720);
    memset(framebuffer, 0, sizeof framebuffer);
    uint32_t image[1280 * 2];
    for (int i = 0; i < 1280 * 2; i++)
        image[i] = 0xAA000000u + (uint32_t)i;
    gpu_intel.present(image, 1280, 10, 1, 4, 1);
    check(framebuffer[1280 + 10] == image[1280 + 10] && framebuffer[1280 + 13] == image[1280 + 13] &&
          framebuffer[1920 + 10] == 0, "present after a mode change uses the new pitch");

    /* The 1440p monitor on pipe B: wider modes get bars above and below. */
    machine(0x46A6, 1, 2560, 1440, 0x1000000);
    connect(1, 3, DDI_MODE_HDMI, 9, &monitor1440);
    gpu_intel.init(&boot);
    check(offers(1680, 1050) && offers(2560, 1440) && !offers(2560, 1600),
          "the monitor's own 1680x1050 is offered, nothing beyond 2560x1440");
    check(gpu_intel.set_mode(1280, 1024) == 0 && programmed(1, 0, 1280, 1024, 380, 0, 1800, 1440, 1),
          "1280x1024 (5:4) on 2560x1440: 1800x1440, bars at the sides");
    check(gpu_intel.set_mode(1680, 1050) == 0 && programmed(1, 0, 1680, 1050, 128, 0, 2304, 1440, 1),
          "1680x1050 (16:10) on 2560x1440: 2304x1440");

    /* The firmware already scales: a 1024x768 framebuffer stretched on a
       1920x1080 panel by scaler 2. Its surface holds 3 MiB only. */
    machine(0x9A49, 0, 1024, 768, 0);
    regs[INTEL_TRANS_HTOTAL(0) / 4] = 2199u << 16 | 1919;
    regs[INTEL_TRANS_VTOTAL(0) / 4] = 1124u << 16 | 1079;
    regs[INTEL_PS_CTRL(0, 1) / 4] = PS_SCALER_EN;
    regs[INTEL_PS_WIN_SZ(0, 1) / 4] = 1920u << 16 | 1080;
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    gpu_intel.init(&boot);
    n = gpu_intel.modes(m, WIN_MODES_MAX_CHECK);
    check(n == 3 && offers(640, 480) && offers(800, 600) && offers(1024, 768) && !offers(1920, 1080) &&
          !offers(1280, 720), "the firmware's 1024x768 surface: only modes that fit in it (3)");
    check(gpu_intel.set_mode(800, 600) == 0 && programmed(0, 1, 800, 600, 240, 0, 1440, 1080, 1) &&
          regs[INTEL_PS_CTRL(0, 0) / 4] == 0,
          "it keeps using the firmware's scaler (2), not a second one");

    /* Both scalers bound to planes: the mode it is in, only. */
    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_PS_CTRL(0, 0) / 4] = PS_SCALER_EN | (2u << 25);
    regs[INTEL_PS_CTRL(0, 1) / 4] = PS_SCALER_EN | (3u << 25);
    gpu_intel.init(&boot);
    n = gpu_intel.modes(m, WIN_MODES_MAX_CHECK);
    check(n == 1 && logged("both pipe scalers are in use") && gpu_intel.set_mode(1280, 720) != 0,
          "both scalers used by planes: one mode, no change");
}

/* The firmware gave pipe p's cursor 32 blocks of display buffer and a
   level-0 watermark, as it would for a cursor it uses. */
static void cursor_buffer(int p)
{
    regs[INTEL_CUR_BUF_CFG(p) / 4] = 0x3FFu << 16 | 0x3E0;
    regs[INTEL_CUR_WM0(p) / 4] = WM_EN | 8;
}

static void cursor_checks(void)
{
    uint32_t arrow[16 * 16];
    for (int i = 0; i < 16 * 16; i++)
        arrow[i] = 0xFF000000u | (uint32_t)i;

    /* No display buffer for the cursor: software pointer, nothing written. */
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    gpu_intel.init(&boot);
    other_writes = 0;
    check(gpu_intel.cursor_image(arrow, 16, 16, 0, 0) != 0 && logged("no display buffer") &&
          other_writes == 0 && gpu_intel.cursor_image(arrow, 16, 16, 0, 0) != 0,
          "cursor: no display buffer from the firmware: software pointer, nothing written");

    /* With one: 4 GTT entries at the top of the 256 MiB aperture. */
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    cursor_buffer(0);
    gpu_intel.init(&boot);
    int r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    int ptes = 1;
    for (int i = 0; i < 4; i++)
        if (pte_at(0x0FFF0000u + (uint32_t)i * 4096) != ((DMA_PHYS + (uint64_t)i * 4096) | 1))
            ptes = 0;
    if (!(pte_at(0x0FFF4000u) & 1) || !(pte_at(0x0FFF5000u) & 1) || pte_at(0x0FFF6000u))
        ptes = 0;
    check(r == 0 && ptes && logged("hardware cursor at graphics address 0fff0000"),
          "cursor: its 16 KiB mapped by 4 GTT entries at 0FFF0000, 2 spare ones after, proven through the aperture");
    check(dma_buf[0] == arrow[0] && dma_buf[64 + 15] == arrow[16 + 15] && dma_buf[16] == 0 &&
          dma_buf[16 * 64] == 0, "cursor: the 16x16 picture in the 64x64 plane, transparent around it");
    gpu_intel.cursor_move(100, 50, 1);
    check(regs[INTEL_CURPOS(0) / 4] == (50u << 16 | 100) && regs[INTEL_CURCNTR(0) / 4] == 0x27 &&
          regs[INTEL_CURBASE(0) / 4] == 0x0FFF0000u && last_write == (uint32_t)INTEL_CURBASE(0),
          "cursor: shown at 100,50: CURPOS, CURCNTR 64x64 ARGB, CURBASE last");
    gpu_intel.cursor_move(-5, -3, 1);
    check(regs[INTEL_CURPOS(0) / 4] == (CURPOS_Y_SIGN | 3u << 16 | CURPOS_X_SIGN | 5),
          "cursor: off the top left edge: sign and magnitude");
    gpu_intel.cursor_move(10, 10, 0);
    check(regs[INTEL_CURCNTR(0) / 4] == 0 && last_write == (uint32_t)INTEL_CURBASE(0),
          "cursor: hidden: CURCNTR 0");
    gpu_intel.cursor_image(arrow, 16, 16, 3, 4);
    gpu_intel.cursor_move(10, 10, 1);
    check(regs[INTEL_CURPOS(0) / 4] == (6u << 16 | 7) && regs[INTEL_CURCNTR(0) / 4] == 0x27,
          "cursor: the hot spot moves the picture (3,4 at 10,10: 7,6)");
    check(gpu_intel.cursor_image(arrow, 65, 16, 0, 0) != 0, "cursor: wider than 64 is refused");

    /* Alder Lake-P on pipe B: its arbitration workaround bit; the top
       entries taken by the firmware, so the next ones down. */
    machine(0x46A6, 1, 2560, 1440, 0x1000000);
    connect(1, 3, DDI_MODE_HDMI, 9, &monitor1440);
    cursor_buffer(1);
    regs[(INTEL_GGTT_OFFSET + 0x0FFF3000u / 4096 * 8) / 4] = 0x7000001;
    gpu_intel.init(&boot);
    r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    gpu_intel.cursor_move(1, 2, 1);
    check(r == 0 && logged("graphics address 0ffe0000") &&
          regs[INTEL_CURCNTR(1) / 4] == (0x27 | CURSOR_ARB_SLOTS_1) &&
          regs[INTEL_CURBASE(1) / 4] == 0x0FFE0000u,
          "cursor: Alder Lake-P pipe B: ARB_SLOTS(1), used GTT entries skipped (0FFE0000)");

    /* A GTT the aperture does not follow: refused, the entries undone. */
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    cursor_buffer(0);
    gtt_broken = 1;
    gpu_intel.init(&boot);
    r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    check(r != 0 && logged("did not read back") && pte_at(0x0FFF0000u) == 0 &&
          pte_at(0x0FFF5000u) == 0 && regs[INTEL_CURCNTR(0) / 4] == 0,
          "cursor: the mapping does not read back: refused, GTT entries cleared, plane untouched");
}

/* Haswell and Broadwell after set_mode: the plane's stride in bytes, no
   size, the panel fitter. */
static int fitted(int p, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t ww, uint32_t wh,
                  uint32_t ctl)
{
    uint32_t pitch = (w * 4 + 63) / 64 * 64;
    return regs[INTEL_PIPESRC(p) / 4] == ((w - 1) << 16 | (h - 1)) &&
           regs[INTEL_PLANE_SIZE(p) / 4] == 0 && regs[INTEL_PLANE_STRIDE(p) / 4] == pitch &&
           regs[INTEL_PF_CTL(p) / 4] == ctl && regs[INTEL_PF_WIN_POS(p) / 4] == (x << 16 | y) &&
           regs[INTEL_PF_WIN_SZ(p) / 4] == (ww << 16 | wh) &&
           last_write == (uint32_t)INTEL_PLANE_SURF(p) && geo_w == w && geo_pitch == pitch;
}

/* Display 7 to 10: HD 5000 and 6000, HD 500s and 600s. */
static void older_checks(void)
{
    const int edp = INTEL_TRANS_EDP;
    uint32_t arrow[16 * 16];
    char line[200];
    for (int i = 0; i < 16 * 16; i++)
        arrow[i] = 0xFF000000u | (uint32_t)i;

    static const struct { uint16_t id; int display; const char *name; } known[] = {
        {0x0A26, 7, "Haswell"},     {0x0A2E, 7, "Haswell"},      {0x0D22, 7, "Haswell"},
        {0x1616, 8, "Broadwell"},   {0x1626, 8, "Broadwell"},    {0x1912, 9, "Skylake"},
        {0x1916, 9, "Skylake"},     {0x5916, 9, "Kaby Lake"},    {0x5912, 9, "Kaby Lake"},
        {0x5917, 9, "Kaby Lake"},   {0x5A85, 9, "Apollo Lake"},  {0x3185, 10, "Gemini Lake"},
        {0x3E92, 9, "Coffee Lake"}, {0x3EA0, 9, "Whiskey Lake"}, {0x9B41, 9, "Comet Lake"},
    };
    int ok = 1, twice = 0;
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; i++) {
        const struct intel_chip *c = find_chip(known[i].id);
        if (!c || c->display != known[i].display || strcmp(c->name, known[i].name))
            ok = 0;
    }
    for (unsigned i = 0; i < sizeof chips / sizeof chips[0]; i++)
        for (const uint16_t *id = chips[i].ids; *id; id++)
            if (find_chip(*id) != &chips[i])
                twice = 1;
    check(ok && !twice, "HD 5000 to UHD 620: known by their ids, no id in two lists");
    check(!find_chip(0x0166) && !find_chip(0x22B0) && !find_chip(0x8A52) && !find_chip(0),
          "Ivy Bridge, Cherry Trail and Ice Lake are not in the table");

    /* A Broadwell laptop (HD 5500): its panel on transcoder EDP, pipe A. */
    older(0x1616, edp, 0, 1920, 1080, 0x40000);
    older_port(edp, 0, DDI_MODE_DP_SST, DDI_EDP_INPUT_A_ON, 0, &panel);
    mon_divider = 270;
    int r = gpu_intel.probe(&boot) ? gpu_intel.init(&boot) : -1;
    check(r == 0 && logged("Broadwell, display version 8") && logged("on: display") &&
          logged("pipe A: 1920x1080 sent") && logged("transcoder EDP drives port A as DisplayPort"),
          "HD 5500 laptop: the panel's transcoder EDP, fed by pipe A: driven");
    check(have_edid && logged("over AUX A): no name, BOE 0974") && other_writes == 0,
          "its panel's EDID, the AUX clock divider found (270); only AUX written");
    printf("---- what it logs:\n%s----\n", log_text);
    other_writes = 0;
    check(gpu_intel.set_mode(1280, 720) == 0 && other_writes == 6 &&
          fitted(0, 1280, 720, 0, 0, 1920, 1080, PF_ENABLE | PF_FILTER_MED_3X3),
          "HD 5500: 1280x720 through the panel fitter, the stride in bytes, no plane size");
    check(gpu_intel.set_mode(1024, 768) == 0 &&
          fitted(0, 1024, 768, 240, 0, 1440, 1080, PF_ENABLE | PF_FILTER_MED_3X3),
          "HD 5500: 1024x768 in the middle");
    check(gpu_intel.set_mode(1920, 1080) == 0 && fitted(0, 1920, 1080, 0, 0, 0, 0, 0),
          "HD 5500: back to the panel's mode, the fitter off");

    /* Its cursor: no watermark, one missing in a level in use, all there. */
    older(0x1616, edp, 0, 1920, 1080, 0x40000);
    gpu_intel.init(&boot);
    other_writes = 0;
    check(gpu_intel.cursor_image(arrow, 16, 16, 0, 0) != 0 && logged("no display buffer") &&
          other_writes == 0, "HD 5500 cursor: no watermark: software pointer, nothing written");
    older(0x1616, edp, 0, 1920, 1080, 0x40000);
    regs[INTEL_WM0_PIPE(0) / 4] = 0x00380006;
    regs[INTEL_WM_LP(1) / 4] = WM_LP_EN | 0x5000;
    gpu_intel.init(&boot);
    check(gpu_intel.cursor_image(arrow, 16, 16, 0, 0) != 0,
          "HD 5500 cursor: a low-power level without it: software pointer");
    older(0x1616, edp, 0, 1920, 1080, 0x40000);
    regs[INTEL_WM0_PIPE(0) / 4] = 0x00380006;
    regs[INTEL_PLANE_CTL(0) / 4] |= DSP_PIPE_GAMMA;
    dma_phys = 0x234567000ull;                          /* above 4 GiB */
    gpu_intel.init(&boot);
    r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    int flushed = gtt_flushed;
    gpu_intel.cursor_move(100, 50, 1);
    check(r == 0 && flushed && pte_at(0x0FFF1000u) == (0x234568000ull | 1) &&
          regs[INTEL_CURCNTR(0) / 4] == (0x27 | CURSOR_PIPE_GAMMA) &&
          regs[INTEL_CURPOS(0) / 4] == (50u << 16 | 100),
          "HD 5500 cursor: mapped above 4 GiB, the GTT flushed, gamma as the plane has it");

    /* Broadwell with a monitor on port C: AUX in the PCH, 24 MHz clock;
       then with the firmware's own divider still in the register. */
    older(0x1626, 1, 1, 2560, 1440, 0x1000000);
    older_port(1, 2, DDI_MODE_DP_SST, 0, 0, &monitor1440);
    mon_divider = 12;
    r = gpu_intel.init(&boot);
    check(r == 0 && logged("pipe B: 2560x1440") && logged("over AUX C): DELL U2719D") &&
          !gm_gated && gate_writes == 2 && regs[INTEL_SOUTH_DSPCLK_GATE / 4] == 0,
          "HD 6000: DisplayPort on port C, its AUX channel in the PCH");
    older(0x1626, 1, 1, 2560, 1440, 0x1000000);
    older_port(1, 2, DDI_MODE_DP_SST, 0, 0, &monitor1440);
    mon_divider = 100;
    regs[(INTEL_AUX_CTL(2) + INTEL_AUX_PCH) / 4] = 100;
    r = gpu_intel.init(&boot);
    check(r == 0 && have_edid, "HD 6000: the AUX divider the firmware left is tried first");

    /* A MacBook-like Haswell (HD 5000), 32-bit GTT entries. */
    older(0x0A26, edp, 0, 1440, 900, 0);
    older_port(edp, 0, DDI_MODE_DP_SST, DDI_EDP_INPUT_A_ON, 0, 0);
    r = gpu_intel.init(&boot);
    check(r == 0 && logged("Haswell, display version 7") && logged("not on this pipe's path") &&
          !offers(1280, 720) && offers(1440, 900) && gpu_intel.set_mode(1280, 720) != 0,
          "HD 5000 laptop, the panel fed past the fitter: driven, one mode");
    older(0x0A26, edp, 0, 1440, 900, 0);
    older_port(edp, 0, DDI_MODE_DP_SST, DDI_EDP_INPUT_A_ONOFF, 0, 0);
    regs[INTEL_WM0_PIPE(0) / 4] = 0x00380006;
    dma_phys = 0x234567000ull;
    gpu_intel.init(&boot);
    check(gpu_intel.set_mode(1280, 720) == 0 &&
          fitted(0, 1280, 720, 0, 45, 1440, 810, PF_ENABLE | PF_FILTER_MED_3X3),
          "HD 5000 laptop, fed through the fitter: 1280x720 on 1440x900, bars above and below");
    r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    check(r == 0 && gtt_flushed && regs[(INTEL_GGTT_OFFSET_HSW + 0xFFF0 * 4) / 4] == 0x34567021u &&
          pte_at(0x0FFF3000u) == (0x23456A000ull | 1),
          "HD 5000 cursor: 32-bit GTT entries, address bits 32 and up in 10:4");
    older(0x0D22, 1, 1, 1920, 1080, 0);
    older_port(1, 1, DDI_MODE_HDMI, 0, 5, &tv);
    gpu_intel.init(&boot);
    check(have_edid && logged("over GMBUS pin 5): SAMSUNG") && gpu_intel.set_mode(1280, 720) == 0 &&
          fitted(1, 1280, 720, 0, 0, 1920, 1080, PF_ENABLE | PF_FILTER_MED_3X3 | 1u << 29),
          "Iris Pro 5200, HDMI on port B: GMBUS pin 5; the fitter told it serves pipe B");
    older(0x0412, 0, 0, 1280, 1024, 0);
    older_port(0, 4, DDI_MODE_FDI, 0, 2, &tv);
    r = gpu_intel.init(&boot);
    check(r == 0 && have_edid && logged("FDI (VGA)") && logged("GMBUS pin 2, VGA"),
          "Haswell, a VGA monitor behind the PCH: EDID on pin 2");

    /* A Skylake laptop (HD 520) and desktops (HD 530, 630). */
    older(0x1916, edp, 0, 1920, 1080, 0);
    older_port(edp, 0, DDI_MODE_DP_SST, DDI_EDP_INPUT_A_ON, 0, &panel);
    cursor_buffer(0);
    regs[INTEL_PLANE_CTL(0) / 4] |= PLANE_CTL_PIPE_CSC | PLANE_CTL_PIPE_GAMMA;
    r = gpu_intel.init(&boot);
    check(r == 0 && have_edid && logged("Skylake, display version 9") && logged("on: PW1 PW2") &&
          other_writes == 0, "HD 520 laptop: transcoder EDP, EDID; colour bits are not the format");
    check(gpu_intel.set_mode(1280, 720) == 0 && programmed(0, 0, 1280, 720, 0, 0, 1920, 1080, 1),
          "HD 520: 1280x720 through a pipe scaler");
    r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    flushed = gtt_flushed;
    gpu_intel.cursor_move(1, 1, 1);
    check(r == 0 && flushed &&
          regs[INTEL_CURCNTR(0) / 4] == (0x27 | CURSOR_PIPE_GAMMA | CURSOR_PIPE_CSC),
          "HD 520 cursor: the GTT flushed, gamma and colour correction as the plane");
    older(0x1912, 1, 1, 1920, 1080, 0);
    older_port(1, 3, DDI_MODE_HDMI, 0, 6, &tv);
    regs[INTEL_SOUTH_DSPCLK_GATE / 4] = 0x1234;
    r = gpu_intel.init(&boot);
    check(r == 0 && have_edid && logged("port D as HDMI") && logged("GMBUS pin 6") && !gm_gated &&
          gate_writes == 2 && regs[INTEL_SOUTH_DSPCLK_GATE / 4] == 0x1234,
          "HD 530, HDMI on port D: pin 6, GMBUS's clock held and then given back");
    older(0x3E92, 0, 0, 1920, 1080, 0);
    older_port(0, 3, DDI_MODE_HDMI, 0, 4, &tv);
    gpu_intel.init(&boot);
    check(have_edid && logged("GMBUS pin 4)"), "UHD 630, HDMI on port D: pin 4");
    older(0x5912, 0, 0, 1920, 1080, 0);
    older_port(0, 1, DDI_MODE_HDMI, 0, 1, &tv);
    gpu_intel.init(&boot);
    check(have_edid && logged("GMBUS pin 1)"), "HD 630 beside a newer PCH: the other pins are tried");
    older(0x1912, 0, 0, 1920, 1080, 0);
    older_port(0, 4, DDI_MODE_DP_SST, 0, 0, &tv);
    mon_port = 0;
    gpu_intel.init(&boot);
    check(have_edid && logged("drives port E as DisplayPort") && logged("over AUX A"),
          "Skylake's port E uses AUX A");

    /* Pipe C has one scaler; a 5K screen is beyond it. */
    older(0x1912, 2, 2, 1920, 1080, 0);
    regs[INTEL_PS_CTRL(2, 0) / 4] = PS_SCALER_EN | (2u << 25);
    gpu_intel.init(&boot);
    check(logged("the pipe's scaler is in use") && gpu_intel.set_mode(1280, 720) != 0,
          "Skylake pipe C: its only scaler taken by a plane: one mode");
    older(0x1912, 0, 0, 5120, 2880, 0);
    r = gpu_intel.init(&boot);
    check(r == 0 && logged("larger than the scaler can fill") && offers(5120, 2880) &&
          !offers(1920, 1080), "Skylake on a 5120x2880 screen: driven, one mode");

    /* Apollo Lake (HD 500) and Gemini Lake (UHD 600). */
    older(0x5A85, 0, 0, 1920, 1080, 0);
    older_port(0, 1, DDI_MODE_HDMI, 0, 1, &tv);
    cursor_buffer(0);
    gpu_intel.init(&boot);
    other_writes = 0;
    r = gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    check(have_edid && logged("GMBUS pin 1)") && !gm_gated &&
          regs[INTEL_CLKGATE_DIS_4 / 4] == 0 && r == 0 && other_writes == 12 && !gtt_flushed,
          "HD 500: HDMI on pin 1, its own clock gate; the GTT needs no flush");
    older(0x3185, 0, 0, 1920, 1080, 0);
    cursor_buffer(0);
    regs[INTEL_PLANE_COLOR_CTL(0) / 4] = PLANE_COLOR_PIPE_GAMMA;
    gpu_intel.init(&boot);
    gpu_intel.cursor_image(arrow, 16, 16, 0, 0);
    gpu_intel.cursor_move(1, 1, 1);
    check(regs[INTEL_CURCNTR(0) / 4] == (0x27 | CURSOR_PIPE_GAMMA),
          "UHD 600 cursor: gamma from PLANE_COLOR_CTL");

    /* Rules from Intel's manuals. A 1366x768 panel: 16:9 is 1364 or 1365
       wide there, a bar of 1 pixel, which the panel fitter does not allow. */
    older(0x1616, edp, 0, 1366, 768, 0);
    boot.fb_pitch = 5504;                               /* 64-byte lines */
    regs[INTEL_PLANE_STRIDE(0) / 4] = 5504;
    r = gpu_intel.init(&boot);
    check(r == 0 && gpu_intel.set_mode(1280, 720) == 0 &&
          fitted(0, 1280, 720, 0, 0, 1366, 768, PF_ENABLE | PF_FILTER_MED_3X3),
          "1280x720 on a 1366x768 panel fills it: no bar of one pixel");
    int bad = 0, tried = 0;
    static const uint16_t screens[][2] = {{1366, 768}, {1440, 900}, {1600, 900}, {1680, 1050},
                                          {1920, 1080}, {1920, 1200}, {2560, 1440}, {3200, 1800},
                                          {3840, 2160}, {4096, 2160}, {1920, 1081}};
    chip = find_chip(0x1616);
    for (unsigned i = 0; i < sizeof screens / sizeof screens[0]; i++) {
        native_w = screens[i][0];
        native_h = screens[i][1];
        for (uint32_t w = 640; w <= native_w; w += 2)
            for (uint32_t h = 480; h <= native_h; h += 1) {
                uint32_t x, y, ww, wh;
                scaler_window(w, h, &x, &y, &ww, &wh);
                tried++;
                if (x == 1 || 2 * x + ww != native_w || 2 * y + wh != native_h || ww < w || wh < h)
                    bad++;
            }
    }
    snprintf(line, sizeof line, "%d pictures on 11 screens: bars equal, never 1 wide, none shrunk", tried);
    check(bad == 0, line);
    older(0x1912, 0, 0, 1920, 1080, 0);
    gpu_intel.init(&boot);
    scan_line = 900;
    gpu_intel.set_mode(1280, 720);
    check(scan_reads > 1 && scan_line > 0 && scan_line < 540 && gpu_intel.width() == 1280,
          "a mode switch waits for the upper half of a frame");
    scan_line = 0;
    regs[INTEL_PIPE_SCANLINE(0) / 4] = 1100;
    check(gpu_intel.set_mode(1024, 768) == 0, "a scan line counter that stands still does not stop it");
    older(0x1912, 1, 1, 1920, 1080, 0);
    regs[INTEL_TRANSCONF(1) / 4] |= 3u << 21;
    gpu_intel.init(&boot);
    check(logged("interlaced: one mode only") && gpu_intel.set_mode(1280, 720) != 0,
          "an interlaced screen: one mode");
    static const struct { uint16_t id; uint32_t reg; } srd[] = {
        {0x0A26, INTEL_SRD_CTL_HSW}, {0x1616, INTEL_SRD_CTL_EDP},
        {0x1916, INTEL_SRD_CTL_EDP}, {0x1916, INTEL_PSR2_CTL_EDP},
    };
    ok = 1;
    for (unsigned i = 0; i < sizeof srd / sizeof srd[0]; i++) {
        older(srd[i].id, edp, 0, 1920, 1080, 0);
        older_port(edp, 0, DDI_MODE_DP_SST, DDI_EDP_INPUT_A_ON, 0, &panel);
        regs[srd[i].reg / 4] = SRD_ENABLE;
        if (gpu_intel.init(&boot) != 0 || writes != 0 || have_edid || !logged("refreshes itself"))
            ok = 0;
    }
    check(ok, "a panel that refreshes itself: driven, its AUX channel not touched");
    older(0x1916, edp, 0, 1920, 1080, 0);
    older_port(edp, 0, DDI_MODE_DP_SST, DDI_EDP_INPUT_A_ON, 0, &panel);
    mon_errors = 3;
    gpu_intel.init(&boot);
    check(have_edid, "AUX: three failed transfers are tried again");

    /* Left alone. */
    static const struct { uint16_t id; uint32_t bit; const char *what, *why; } odd[] = {
        {0x1616, DSP_TILED, "Broadwell, a tiled plane", "tiled"},
        {0x1616, 8u << 26, "Broadwell, red in the low byte", "not XRGB 8888"},
        {0x1616, DSP_ROTATE_180, "Broadwell, the plane upside down", "rotated"},
        {0x1916, PLANE_CTL_ORDER_RGBX, "Skylake, red in the low byte", "not XRGB 8888"},
        {0x1916, 1u << 10, "Skylake, a tiled plane", "tiled"},
        {0x1916, 2, "Skylake, the plane upside down", "rotated"},
    };
    for (unsigned i = 0; i < sizeof odd / sizeof odd[0]; i++) {
        older(odd[i].id, 0, 0, 1920, 1080, 0);
        regs[INTEL_PLANE_CTL(0) / 4] |= odd[i].bit;
        refused(odd[i].what, odd[i].why);
    }
    older(0x1916, edp, 0, 1920, 1080, 0);
    older_port(edp, 0, DDI_MODE_DP_SST, 2, 0, 0);
    refused("transcoder EDP fed by nothing known", "names no pipe");
    older(0x1616, 0, 0, 1920, 1080, 0);
    boot.bar[0].size = 4 << 20;
    snprintf(line, sizeof line, "Broadwell with Haswell's 4 MiB of registers");
    refused(line, "BAR0");
}

int main(void)
{
    char line[200];

    edid_checks();

    /* Not ours: other cards, older Intel. */
    machine(0x9A49, 0, 1920, 1080, 0);
    boot.pci_vendor = 0x15AD;
    boot.pci_device = 0x0405;
    check(!gpu_intel.probe(&boot), "VMware SVGA II is not Intel");
    boot.pci_vendor = 0x80EE;
    boot.pci_device = 0xBEEF;
    check(!gpu_intel.probe(&boot), "VirtualBox VGA is not Intel");
    boot.pci_vendor = 0x8086;
    boot.pci_device = 0x0166;
    check(!gpu_intel.probe(&boot), "an Ivy Bridge (HD 4000) is not in the table");
    boot.pci_device = 0x9A49;
    boot.pci_class = 0x04;
    check(!gpu_intel.probe(&boot), "an Intel device that is not a display is not ours");

    /* A Tiger Lake laptop: pipe A at 1920x1080 on its eDP panel (port A). */
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    check(gpu_intel.probe(&boot), "Tiger Lake 9A49 is ours");
    int r = gpu_intel.init(&boot);
    check(r == 0 && gpu_intel.width() == 1920 && gpu_intel.height() == 1080,
          "Tiger Lake, pipe A: drives the 1920x1080 framebuffer");
    check(logged("Tiger Lake, display version 12") && logged("pipe A: 1920x1080 sent") &&
          logged("on: PW2 PW3"), "its log names the chip, the pipe and the power wells");
    check(logged("drives port A as DisplayPort") && have_edid &&
          logged("EDID 1.4 over AUX A): no name, BOE 0974, native 1920x1080 at 60 Hz"),
          "the panel's EDID over AUX A");
    check(other_writes == 0, "it wrote only to the AUX channel");
    printf("---- what it logs (the display server prints this at boot):\n%s----\n", log_text);
    uint32_t image[64 * 4];
    for (int i = 0; i < 64 * 4; i++)
        image[i] = 0x00112233 + i;
    gpu_intel.present(image, 64, 2, 1, 3, 2);
    check(framebuffer[1920 + 2] == image[64 + 2] && framebuffer[1920 * 2 + 4] == image[128 + 4] &&
          framebuffer[1920 + 1] == 0 && framebuffer[1920 + 5] == 0,
          "present copies the rectangle into the framebuffer");

    /* The same laptop, the panel slow to answer: it defers twice. */
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 0, DDI_MODE_DP_SST, 0, &panel);
    mon_defers = 2;
    r = gpu_intel.init(&boot);
    check(r == 0 && have_edid && mon_defers == 0, "AUX: a monitor that defers is asked again");

    /* An Alder Lake-P with a 1440p monitor over HDMI on TC1 (port D),
       pipe B, the surface 16 MiB into graphics memory. */
    machine(0x46A6, 1, 2560, 1440, 0x1000000);
    connect(1, 3, DDI_MODE_HDMI, 9, &monitor1440);
    r = gpu_intel.init(&boot);
    check(r == 0 && gpu_intel.width() == 2560 && logged("Alder Lake-P, display version 13") &&
          logged("pipe B: 2560x1440"), "Alder Lake-P, pipe B, surface at 16 MiB: driven");
    check(logged("port D (TC1) as HDMI") && logged("over GMBUS pin 9): DELL U2719D") &&
          logged("its modes: 2560x1440 1920x1080 1680x1050 1280x1024"),
          "HDMI on TC1: EDID on GMBUS pin 9, the name and the modes");
    check(other_writes == 0, "it wrote only to GMBUS");
    check(!gm_active && regs[INTEL_GMBUS0 / 4] == 0 && gm_pin == 0, "GMBUS is left free (no pin)");

    /* A Rocket Lake whose HDMI monitor is on another pin than expected:
       the others are tried. It has no pipe D: TRANSCONF D is never read. */
    machine(0x4C8A, 2, 1280, 1024, 0);
    regs[INTEL_TRANSCONF(3) / 4] = TRANSCONF_ENABLE | TRANSCONF_STATE;
    connect(2, 1, DDI_MODE_HDMI, 10, &tv);
    r = gpu_intel.init(&boot);
    check(r == 0 && logged("pipe C") && !logged("transcoder D"), "Rocket Lake: pipes A..C only");
    check(have_edid && logged("over GMBUS pin 10): SAMSUNG"),
          "a monitor on an unexpected GMBUS pin is found");

    /* No answer from the monitor: still driven, without an EDID. */
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 0, DDI_MODE_DP_SST, 0, 0);
    r = gpu_intel.init(&boot);
    check(r == 0 && !have_edid && logged("no EDID from the monitor (no answer)"),
          "a silent DP monitor: driven, no EDID");
    machine(0x9A49, 0, 1920, 1080, 0);
    connect(0, 2, DDI_MODE_HDMI, 3, &tv);
    mon_edid[100] ^= 0xFF;
    r = gpu_intel.init(&boot);
    check(r == 0 && !have_edid && logged("bad checksum") && !gm_active && gm_pin == 0,
          "a corrupt EDID on HDMI: refused, GMBUS left free");

    mode_checks();
    cursor_checks();
    older_checks();

    /* Machines it must leave alone. */
    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_TRANSCONF(0) / 4] = 0;
    refused("everything powered off", "no transcoder is running");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_TRANSCONF(0) / 4] = TRANSCONF_ENABLE;          /* asked, not running */
    refused("a transcoder enabled but not running", "no transcoder is running");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_TRANSCONF(0) / 4] = 0xFFFFFFFF;                 /* the device is gone */
    refused("registers reading all ones", "no transcoder is running");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_PLANE_CTL(0) / 4] |= 1u << 10;                  /* X-tiled */
    refused("an X-tiled plane", "tiled");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_PLANE_CTL(0) / 4] = PLANE_CTL_ENABLE | (8u << 24);   /* not XRGB8888 */
    refused("another pixel format", "not XRGB 8888");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_PLANE_CTL(0) / 4] &= ~PLANE_CTL_ENABLE;
    refused("the plane off", "the plane is off");

    machine(0x9A49, 0, 1920, 1080, 0);
    boot.fb_width = 1024;
    boot.fb_height = 768;
    boot.fb_pitch = 4096;
    refused("GRUB's framebuffer a different size", "not the framebuffer's size");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_PLANE_STRIDE(0) / 4] = 8192 / 64;
    refused("a padded stride GRUB does not know", "pitch");

    machine(0x9A49, 0, 1920, 1080, 0);
    boot.fb_phys = APERTURE + 0x2000000;
    refused("the framebuffer somewhere else", "not the plane's surface");

    machine(0x9A49, 0, 1920, 1080, 0);
    regs[INTEL_PLANE_OFFSET(0) / 4] = 8;
    refused("a plane panned inside its surface", "does not start");

    machine(0x9A49, 0, 1920, 1080, 0);
    boot.bar[0].addr = 0;
    refused("BAR0 not mapped", "BAR0");

    snprintf(line, sizeof line, "%d of %d checks passed", checks - failures, checks);
    printf("%s\n", line);
    return failures ? 1 : 0;
}
