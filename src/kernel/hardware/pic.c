#include "pic.h"
#include "io.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

#define ICW1_INIT 0x10      /* start initialization sequence */
#define ICW1_ICW4 0x01      /* ICW4 will follow */
#define ICW4_8086 0x01      /* 8086 mode (not the ancient 8080 mode) */

#define OCW2_EOI  0x20      /* non-specific end of interrupt */
#define OCW3_READ_ISR 0x0B  /* next read from CMD returns the In-Service Register */

void pic_init(void)
{
    /*
     * The BIOS leaves IRQ 0-7 on vectors 8-15, which are CPU exceptions in
     * protected/long mode (IRQ 0, the timer, would look like a Double Fault).
     * Re-initialize both chips with new vector offsets.
     */
    outb(PIC1_CMD, ICW1_INIT | ICW1_ICW4);  io_wait();
    outb(PIC2_CMD, ICW1_INIT | ICW1_ICW4);  io_wait();
    outb(PIC1_DATA, PIC_IRQ_BASE);          io_wait();  /* ICW2: master vector offset */
    outb(PIC2_DATA, PIC_IRQ_BASE + 8);      io_wait();  /* ICW2: slave vector offset  */
    outb(PIC1_DATA, 1 << 2);                io_wait();  /* ICW3: slave sits on IRQ 2  */
    outb(PIC2_DATA, 2);                     io_wait();  /* ICW3: slave's cascade id   */
    outb(PIC1_DATA, ICW4_8086);             io_wait();
    outb(PIC2_DATA, ICW4_8086);             io_wait();

    /* Mask everything. Drivers unmask their IRQ when they register. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void pic_mask(uint8_t irq)
{
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) | (uint8_t)(1 << (irq & 7)));
}

void pic_unmask(uint8_t irq)
{
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) & (uint8_t)~(1 << (irq & 7)));

    /* Slave IRQs only reach the CPU if the cascade line (IRQ 2) is open. */
    if (irq >= 8)
        pic_unmask(2);
}

void pic_send_eoi(uint8_t irq)
{
    /* An IRQ from the slave went through both chips: both need an EOI. */
    if (irq >= 8)
        outb(PIC2_CMD, OCW2_EOI);
    outb(PIC1_CMD, OCW2_EOI);
}

/*
 * IRQ 7 and IRQ 15 can be "spurious": the line went away between the PIC
 * raising it and the CPU acknowledging it. The PIC then reports the lowest
 * priority IRQ of the chip, but its In-Service bit is not set.
 * A spurious IRQ must not get an EOI from its own chip, but a spurious IRQ 15
 * still needs one for the master (which did see the cascade on IRQ 2).
 */
int pic_is_spurious(uint8_t irq)
{
    if (irq != 7 && irq != 15)
        return 0;

    uint16_t cmd = irq == 7 ? PIC1_CMD : PIC2_CMD;
    outb(cmd, OCW3_READ_ISR);
    if (inb(cmd) & 0x80)
        return 0;           /* bit 7 set: a real IRQ 7/15 */

    if (irq == 15)
        outb(PIC1_CMD, OCW2_EOI);
    return 1;
}
