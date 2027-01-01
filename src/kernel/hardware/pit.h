#pragma once
#include <stdint.h>

/* Program channel 0 to interrupt (IRQ 0) about hz times a second; returns
   the rate it really runs at. The handler is timer.c's. */
uint32_t pit_start(uint32_t hz);

/* Busy-wait about us microseconds (at most ~55 ms) on channel 2, with
   interrupts off if need be. 0 if the PIT never finished: it is gated off
   or missing. */
int pit_wait_us(uint32_t us);
