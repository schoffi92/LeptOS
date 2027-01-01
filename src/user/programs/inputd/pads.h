#pragma once

#include <stdint.h>

/* pads.c: the pad service (rat/pad.h). A call whose op is a PAD_* one;
   and the rumble timer: ms until it wants to run again (0: no timer). */
void pads_call(uint64_t client, uint32_t uid, const void *req, uint64_t len);
uint64_t pads_tick(void);
