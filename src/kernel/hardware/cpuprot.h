#pragma once

/* Turn on the CPU's own protections of the kernel against user programs,
   where the CPU has them (SMEP, UMIP), and turn off what we do not use
   (the syscall instruction). Once, at boot, after the IDT. */
void cpu_protect_init(void);
void cpu_protect_init_cpu(void);    /* another core, quietly (smp.c) */
