#pragma once

#include <stddef.h>
#include <stdint.h>

/* midi.c: USB MIDI devices, and the service "midi" (rat/midi.h). xhcid.c
   moves the bytes (xhc.h, pipes). */

/* A device's configuration descriptor, before it is configured: 1 if it has
   a MIDI interface (midi_attach comes next, once it is configured). */
int midi_config(int dev, const uint8_t *config, int len);
void midi_attach(int dev);
void midi_detach(int dev);      /* it is gone (or was never ours: nothing) */

/* A transfer on endpoint context `dci` finished: 1 if it was ours. */
int midi_event(int dev, int dci, int code, uint32_t residue);

/* A call: 1 if it was for "midi". client: whom to reply to, now or later. */
int midi_call(uint64_t client, const uint8_t *call, uint64_t len);
void midi_tick(void);           /* the main loop */
