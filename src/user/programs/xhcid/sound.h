#pragma once

#include <stdint.h>
#include "rat.h"

/*
 * USB sound cards in xhcid (USB Audio Class 1 and 2): sound.c plays what
 * audiod mixes and records the microphone; xhcid.c moves the packets.
 */

/* Device dev has sound interfaces: use it, if none is in use yet. 1: it is
   the sound card now; 0: another one is, ask again when it has gone; -1: we
   cannot use this one (the log says why). */
int usbsnd_attach(int dev);
void usbsnd_detach(int dev);    /* it is gone (or was never ours: nothing) */
int usbsnd_busy(void);          /* there is one in use */

/* A transfer on endpoint context `dci` finished: 1 if it was ours. */
int usbsnd_event(int dev, int dci, uint64_t trb, int code, uint32_t residue);

/* The main loop: keep it playing. */
void usbsnd_tick(void);
/* A message: 1 if it was audiod's. */
int usbsnd_message(int64_t from, const struct rat_message *m);
