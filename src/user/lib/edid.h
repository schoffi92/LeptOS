#pragma once

/*
 * EDID: the 128-byte block a monitor describes itself with (VESA E-EDID
 * 1.3/1.4), read from it over DDC (I2C address 0x50). This parses the
 * base block: who made the monitor, its name, its preferred (native)
 * mode, and the modes it lists. Extension blocks (CEA for HDMI's extra
 * modes, DisplayID) are not read.
 *
 * Pure C with no system calls: the display backends use it, and
 * tools/intel-check tests it on the build machine.
 */

#include <stdint.h>
#include <stddef.h>

#define EDID_BLOCK      128
#define EDID_MAX_MODES  32

struct edid_mode {
    uint16_t width, height;
    uint16_t refresh;           /* Hz, rounded */
};

struct edid_info {
    char vendor[4];             /* the PNP id, e.g. "DEL" */
    uint16_t product;
    uint8_t version, revision;  /* 1, 3 or 4 */
    char name[14];              /* the monitor name descriptor; "" if none */
    struct edid_mode preferred; /* the first detailed timing; 0x0 if none */
    uint16_t width_mm, height_mm;   /* from the preferred timing, 0 = unknown */
    int count;                  /* modes[0..count): the preferred first, no repeats */
    struct edid_mode modes[EDID_MAX_MODES];
};

enum {
    EDID_OK = 0,
    EDID_SHORT = -1,            /* fewer than 128 bytes */
    EDID_BAD_HEADER = -2,       /* not 00 FF FF FF FF FF FF 00 */
    EDID_BAD_CHECKSUM = -3,     /* the bytes do not add up to 0 mod 256 */
};

/* Parse block 0 of an EDID. EDID_OK and *out filled, or an EDID_ error. */
int edid_parse(const uint8_t *data, size_t length, struct edid_info *out);

/* A short error name for a log. */
const char *edid_error(int error);
