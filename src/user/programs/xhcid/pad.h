#pragma once

#include <stdint.h>

/* pad.c: HID pads and joysticks. pad_attach parses a HID interface's
   report descriptor: a pad slot, or -1 (not a pad, or no room). */
int pad_attach(const char *where, const char *name, uint16_t vendor, uint16_t product,
               const uint8_t *desc, int len);
void pad_report(int slot, const uint8_t *report, int len);     /* an interrupt IN report */
void pad_detach(int slot);
/* A rumble output report for it (the report id in out[0]): its length, 0
   when it cannot rumble. out has room bytes, 64 at least. */
int pad_rumble(int slot, uint16_t strong, uint16_t weak, uint8_t *out, int room);

