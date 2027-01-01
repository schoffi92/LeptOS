#include "pit.h"
#include "io.h"

/*
 * The 8253/8254 programmable interval timer: three counters fed by a
 * 1.193182 MHz clock. Channel 0 raises IRQ 0 each time it counts down
 * (the system tick when there is no local APIC timer, timer.c); channel 2
 * is gated by bit 0 of port 0x61 and shows its output in bit 5 there, so
 * it can be waited on with interrupts off (pit_wait_us).
 *
 * Newer chipsets may gate the PIT off entirely to save power. Nothing here
 * waits for it without a bound.
 */
#define PIT_BASE_HZ  1193182    /* input clock of the PIT */
#define PIT_CH0_DATA 0x40
#define PIT_CH2_DATA 0x42
#define PIT_CMD      0x43
#define PORT_B       0x61       /* bit 0: channel 2 gate, bit 1: speaker, bit 5: OUT2 */

/*
 * Command byte 0x36 = 00 11 011 0:
 *   00  channel 0
 *   11  access mode: low byte, then high byte of the divisor
 *   011 mode 3: square wave generator (one IRQ per period)
 *   0   16-bit binary counter
 * Command byte 0xB0 = 10 11 000 0: channel 2, both bytes, mode 0 (OUT goes
 * high when the count reaches 0).
 */
#define PIT_CMD_CH0_SQUARE 0x36
#define PIT_CMD_CH2_ONESHOT 0xB0

uint32_t pit_start(uint32_t hz)
{
    /* The divisor is 16 bits, so the slowest rate is ~19 Hz. */
    uint32_t divisor = PIT_BASE_HZ / hz;
    if (divisor > 0xFFFF)
        divisor = 0xFFFF;
    if (divisor < 1)
        divisor = 1;
    outb(PIT_CMD, PIT_CMD_CH0_SQUARE);
    outb(PIT_CH0_DATA, (uint8_t)(divisor & 0xFF));
    outb(PIT_CH0_DATA, (uint8_t)(divisor >> 8));
    return PIT_BASE_HZ / divisor;
}

int pit_wait_us(uint32_t us)
{
    uint32_t count = (uint32_t)((uint64_t)PIT_BASE_HZ * us / 1000000);
    if (count > 0xFFFF)
        count = 0xFFFF;                 /* at most ~55 ms */
    if (count < 1)
        count = 1;
    uint8_t b = (uint8_t)((inb(PORT_B) & ~0x02) | 0x01);   /* gate on, speaker off */
    outb(PORT_B, b);
    outb(PIT_CMD, PIT_CMD_CH2_ONESHOT);
    outb(PIT_CH2_DATA, (uint8_t)(count & 0xFF));
    outb(PIT_CH2_DATA, (uint8_t)(count >> 8));
    /* A low-to-high edge on the gate starts the count. */
    outb(PORT_B, (uint8_t)(b & ~0x01));
    outb(PORT_B, b);
    /* A port read takes about a microsecond: this gives up after a second
       or more, far past the 55 ms the count can last. */
    for (uint32_t i = 0; i < 2000000u; i++)
        if (inb(PORT_B) & 0x20)
            return 1;
    return 0;
}
