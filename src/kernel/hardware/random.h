#pragma once

#include <stdint.h>

/* The kernel's random number generator: see random.c. */

void random_init(void);                         /* self-test, then seed */
void random_irq(uint8_t irq);                   /* an interrupt happened: its timing is input */
void random_add(const void *data, uint64_t len);        /* more input (not secret-sensitive) */
void random_get(void *out, uint64_t len);       /* cryptographic-quality bytes */
const char *random_source(void);                /* what seeded it, for the boot log */
