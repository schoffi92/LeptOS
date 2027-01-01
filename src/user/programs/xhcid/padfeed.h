#pragma once

#include <stdint.h>
#include <rat/pad.h>

/* padfeed.c: a pad as inputd knows it. */
struct padfeed {
    int id;                     /* inputd's id; -1: not attached (yet) */
    uint32_t driver_slot;       /* ours, for rumble: PADFEED_* | slot */
    struct pad_info info;
    struct pad_raw last;
    int have;
};

#define PADFEED_HID  0x100      /* driver_slot: a pad.c slot */
#define PADFEED_XBOX 0x200      /* an xbox.c slot */

void padfeed_init(struct padfeed *f, const struct pad_info *info, uint32_t driver_slot);
void padfeed_state(struct padfeed *f, const struct pad_raw *r);    /* fed if it changed */
void padfeed_detach(struct padfeed *f);
uint64_t padfeed_input_pid(void);       /* inputd's pid once known, else 0 */
void padfeed_tick(void);                /* from the main loop: attach the waiting ones */
