#pragma once

#include <stdint.h>

/* xbox.c: Xbox 360 (XInput) and Xbox One/Series (GIP) controllers. */
enum { XBOX_360 = 1, XBOX_ONE = 2 };

int xbox_attach(int type, const char *where, const char *name, uint16_t vendor,
                uint16_t product);                                  /* a slot, or -1 */
/* A rumble packet (motors 0..65535; both 0: stop): its length. */
int xbox_rumble(int slot, uint16_t strong, uint16_t weak, uint8_t *out);
/* The n-th packet to send once its endpoints run: its length, 0 when done. */
int xbox_init_packet(int slot, int n, uint8_t *out);
/* A packet from the pad; the length of one to send back (an ack), or 0. */
int xbox_report(int slot, const uint8_t *r, int len, uint8_t *reply);
void xbox_detach(int slot);
