#pragma once

/* Bringing the machine down. Each of these is meant never to return; if the
   hardware refuses, they fall back to halting the CPU. */

void power_reboot(void);     /* reset the machine */
void power_off(void);        /* ACPI soft power-off, else halt */
void power_halt(void);       /* stop the CPU for good (interrupts off) */

/* Has the power button been pressed since the last call? 1 or 0, or
   RAT_ENXIO: this machine has no ACPI fixed power button. */
int power_button(void);
