#pragma once

#include <stdint.h>

/* Legacy 8259 PIC pair: master handles IRQ 0-7, slave IRQ 8-15 (via IRQ 2). */

#define PIC_IRQ_BASE 32     /* IRQ n arrives as vector PIC_IRQ_BASE + n */
#define PIC_IRQ_COUNT 16

void pic_init(void);
void pic_mask(uint8_t irq);
void pic_unmask(uint8_t irq);
void pic_send_eoi(uint8_t irq);
int  pic_is_spurious(uint8_t irq);
