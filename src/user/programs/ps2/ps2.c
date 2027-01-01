/*
 * ps2 - driver for the PS/2 controller (8042): keyboard and mouse.
 *
 * Keyboard and mouse sit on the same controller and share its two ports,
 * so one driver owns both. The kernel has granted:
 *   0x60  data port: the next byte, from the keyboard or from the mouse
 *   0x64  status port (read) / controller commands (write)
 *         status bit 0 = a byte is waiting, bit 1 = the controller is still
 *         busy with our last write, bit 5 = the waiting byte is from the mouse
 *   IRQ 1 (keyboard) and IRQ 12 (mouse), as RAT_MSG_IRQ messages from pid 0
 *
 * Keyboard: scancode set 1 (one byte per press, + 0x80 on release, E0 prefix
 * for the keys added later). Mouse: 3-byte packets (buttons, X, Y).
 *
 * It has no clients of its own: every key (raw: scancode, E0, pressed) and
 * every mouse packet goes to the input service, inputd ("input"), which
 * keeps the modifiers, repeats held keys and serves the subscribers
 * (rat/input.h). The keyboard's own repeats are sent too; inputd drops
 * them.
 */

#include "rat.h"
#include "io.h"
#include <rat/input.h>

#define PS2_DATA    0x60
#define PS2_STATUS  0x64            /* read: status */
#define PS2_COMMAND 0x64            /* write: controller command */

#define STATUS_OUTPUT_FULL  0x01    /* a byte waits in PS2_DATA */
#define STATUS_INPUT_FULL   0x02    /* the controller has not taken our last write */
#define STATUS_FROM_MOUSE   0x20

#define KEYBOARD_IRQ 1
#define MOUSE_IRQ    12

/* Controller commands (to PS2_COMMAND) */
#define CMD_READ_CONFIG   0x20
#define CMD_WRITE_CONFIG  0x60
#define CMD_ENABLE_AUX    0xA8      /* turn on the second ("auxiliary") port: the mouse */
#define CMD_TO_MOUSE      0xD4      /* the next data byte goes to the mouse */
#define CONFIG_AUX_IRQ    0x02      /* config byte: IRQ 12 for mouse bytes */
#define CONFIG_AUX_CLOCK_OFF 0x20   /* config byte: mouse clock disabled */

/* Mouse commands (through CMD_TO_MOUSE) */
#define MOUSE_SET_DEFAULTS 0xF6
#define MOUSE_ENABLE       0xF4     /* start sending movement packets */
#define MOUSE_SAMPLE_RATE  0xF3     /* the next byte: reports per second */
#define MOUSE_GET_ID       0xF2     /* answers the device id: 0 plain, 3 wheel */
#define MOUSE_ACK          0xFA

#define SC_LEFT_SHIFT  0x2A
#define SC_RIGHT_SHIFT 0x36
#define SC_EXTENDED    0xE0
#define SC_RELEASED    0x80

static int64_t input = -1;          /* inputd */
static int packet_size = 3;         /* 4 once the mouse says it has a wheel */

static void feed(const struct input_feed *f)
{
    int64_t status;
    sys_call((uint64_t)input, f, sizeof *f, &status, sizeof status);
}

/* ------------------------------------------------------------------------ */
/* The controller                                                           */
/* ------------------------------------------------------------------------ */

/* The controller is slow: before every write, wait until it has taken the
   previous one; before reading, wait until a byte is there. Give up after a
   while instead of hanging if the hardware does not answer. */
static int wait_can_write(void)
{
    for (int i = 0; i < 100000; i++)
        if (!(inb(PS2_STATUS) & STATUS_INPUT_FULL))
            return 0;
    return -1;
}

static int read_byte(void)
{
    for (int i = 0; i < 100000; i++)
        if (inb(PS2_STATUS) & STATUS_OUTPUT_FULL)
            return inb(PS2_DATA);
    return -1;
}

static void controller_command(uint8_t cmd)
{
    wait_can_write();
    outb(PS2_COMMAND, cmd);
}

static void controller_data(uint8_t byte)
{
    wait_can_write();
    outb(PS2_DATA, byte);
}

/* Send a command to the mouse; it answers MOUSE_ACK. */
static int mouse_command(uint8_t cmd)
{
    controller_command(CMD_TO_MOUSE);
    controller_data(cmd);
    return read_byte() == MOUSE_ACK ? 0 : -1;
}

static int mouse_init(void)
{
    controller_command(CMD_ENABLE_AUX);

    controller_command(CMD_READ_CONFIG);
    int config = read_byte();
    if (config < 0)
        return -1;
    config = (config | CONFIG_AUX_IRQ) & ~CONFIG_AUX_CLOCK_OFF;
    controller_command(CMD_WRITE_CONFIG);
    controller_data((uint8_t)config);

    if (mouse_command(MOUSE_SET_DEFAULTS) < 0)
        return -1;
    /* The IntelliMouse knock: sample rates 200, 100, 80 in a row switch a
       wheel mouse (and VirtualBox's and QEMU's) to 4-byte packets, and it
       then says id 3. A plain mouse just takes the rates and stays at 0. */
    static const uint8_t knock[] = { 200, 100, 80 };
    for (int i = 0; i < 3; i++)
        if (mouse_command(MOUSE_SAMPLE_RATE) < 0 || mouse_command(knock[i]) < 0)
            break;
    if (mouse_command(MOUSE_GET_ID) == 0 && read_byte() == 3)
        packet_size = 4;
    if (mouse_command(MOUSE_ENABLE) < 0)
        return -1;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Keyboard                                                                 */
/* ------------------------------------------------------------------------ */

static int extended_prefix;

static void keyboard_byte(uint8_t byte)
{
    if (byte == SC_EXTENDED) {
        extended_prefix = 1;            /* the next byte belongs to it */
        return;
    }
    struct input_feed f = { .kind = INPUT_FEED_KEY, .scancode = byte & ~SC_RELEASED,
                            .pressed = !(byte & SC_RELEASED), .extended = (uint8_t)extended_prefix };
    extended_prefix = 0;
    /* E0 2A / E0 36 are "fake shifts" some keyboards send around the grey
       keys (arrows, PgUp...) while Shift is held: not real keys. */
    if (f.extended && (f.scancode == SC_LEFT_SHIFT || f.scancode == SC_RIGHT_SHIFT))
        return;
    feed(&f);
}

/* ------------------------------------------------------------------------ */
/* Mouse                                                                    */
/* ------------------------------------------------------------------------ */

/*
 * A packet is 3 bytes (4 with a wheel):
 *   byte 0: bit 0 left, bit 1 right, bit 2 middle button, bit 3 always 1,
 *           bit 4 sign of X, bit 5 sign of Y, bits 6/7 overflow
 *   byte 1: X movement (low 8 bits of a 9-bit signed number)
 *   byte 2: Y movement (same; PS/2 counts Y upwards)
 *   byte 3: wheel notches, signed; positive towards the user
 */
static uint8_t packet[4];
static int packet_len;

static void mouse_byte(uint8_t byte)
{
    /* Bit 3 of the first byte is always set: if it is not, we are in the
       middle of a packet (a byte got lost). Skip until we are in step. */
    if (packet_len == 0 && !(byte & 0x08))
        return;
    packet[packet_len++] = byte;
    if (packet_len < packet_size)
        return;
    packet_len = 0;

    if (packet[0] & 0xC0)
        return;                         /* overflow: the numbers are useless */

    /* The 9th bit (the sign) lives in byte 0. */
    int dx = (int)packet[1] - ((packet[0] << 4) & 0x100);
    int dy = (int)packet[2] - ((packet[0] << 3) & 0x100);

    struct input_feed f = {
        .kind = INPUT_FEED_MOUSE,
        .mouse = { .dx = (int16_t)dx,
                   .dy = (int16_t)-dy,  /* screens count Y downwards */
                   .buttons = packet[0] & 0x07,
                   .wheel = packet_size == 4 ? (int8_t)packet[3] : 0 },
    };
    feed(&f);
}

/* ------------------------------------------------------------------------ */

/* Read every byte the controller has, and hand it to the right device. A real
   controller holds a byte or two; the limit keeps a stuck status bit from
   holding us here for ever. */
static void drain_controller(int deliver)
{
    uint8_t status;
    for (int n = 0; n < 256 && ((status = inb(PS2_STATUS)) & STATUS_OUTPUT_FULL); n++) {
        uint8_t byte = inb(PS2_DATA);
        if (!deliver)
            continue;
        if (status & STATUS_FROM_MOUSE)
            mouse_byte(byte);
        else
            keyboard_byte(byte);
    }
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    /* Many UEFI PCs have no 8042 at all (their keyboard is on USB). Its
       ports then read 0xFF: every status bit set, which a real controller
       never shows. Leave quietly instead of driving nothing. */
    if (inb(PS2_STATUS) == 0xFF) {
        print("ps2: no PS/2 controller\n");
        return 0;
    }

    /* Throw away keys pressed before we existed (e.g. in the GRUB menu). */
    drain_controller(0);
    int mouse_ok = mouse_init() == 0;
    drain_controller(0);

    input = sys_lookup("input");
    for (int tries = 0; input < 0 && tries < 200; tries++) {
        sys_sleep(10);
        input = sys_lookup("input");
    }
    if (input < 0) {
        print("ps2: no input service ('input')\n");
        return 1;
    }
    sys_register("ps2");
    rat_printf("PS/2 driver ready: keyboard (IRQ 1)%s\n",
               mouse_ok ? (packet_size == 4 ? ", wheel mouse (IRQ 12)" : ", mouse (IRQ 12)") : "; no mouse found");

    for (;;) {
        struct rat_message msg;
        int64_t from = sys_receive(&msg);
        if (from < 0)
            continue;

        if (from == RAT_KERNEL_PID && msg.type == RAT_MSG_IRQ) {
            drain_controller(1);
            sys_irq_ack(msg.data[0]);   /* whichever of IRQ 1 / 12 this was */
        }
    }
}
