#pragma once

#include <stdint.h>

/* USB HID boot-protocol keyboards and mice, fed to inputd (hid.c). */

struct hid_keyboard {
    uint8_t last[8];            /* the previous report */
};

/* A keyboard report: feeds inputd the keys that changed. Returns 1 if
   Caps Lock was pressed (the caller toggles the keyboard's LED). */
int hid_keyboard(struct hid_keyboard *k, const uint8_t *report, int len);

/* A mouse report: feeds inputd the movement and buttons. */
void hid_mouse(const uint8_t *report, int len);
