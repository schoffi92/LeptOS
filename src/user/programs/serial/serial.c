/*
 * serial - 16550 UART driver for COM2, in user space.
 *
 * The kernel keeps COM1 for its own boot and panic messages; this driver
 * owns COM2 and was granted exactly its hardware:
 *   ports 0x2F8..0x2FF   the UART's registers
 *   IRQ 3                "data has arrived", as RAT_MSG_IRQ from pid 0
 *
 * It serves two kinds of events from one place: calls from clients (write,
 * read) and IRQ notices (bytes received). accept with RAT_ACCEPT_MESSAGES
 * returns RAT_EMSG when a notice is waiting, so neither kind can be stuck
 * behind the other.
 *
 * A read that finds no bytes is not answered at once: the driver notes the
 * caller (who stays blocked in its call) and replies when bytes arrive.
 */

#include "rat.h"
#include "io.h"
#include <rat/serial.h>

#define COM2      0x2F8
#define COM2_IRQ  3

/* UART registers (offsets from the base port) */
#define REG_DATA  0     /* receive / transmit; divisor low when DLAB = 1 */
#define REG_IER   1     /* interrupt enable;   divisor high when DLAB = 1 */
#define REG_FCR   2     /* FIFO control (write) / interrupt identification (read) */
#define REG_LCR   3     /* line control */
#define REG_MCR   4     /* modem control */
#define REG_LSR   5     /* line status */
#define REG_SCR   7     /* scratch: a free byte, handy to see if a UART is there */

#define LSR_DATA_READY 0x01
#define LSR_THR_EMPTY  0x20     /* room to send the next byte */

#define RX_SIZE 4096

static uint8_t rx[RX_SIZE];     /* received bytes nobody has read yet */
static uint32_t rx_head, rx_count, rx_dropped;

static uint64_t reader;         /* pid of a client waiting in SERIAL_READ, 0 = none */
static uint32_t reader_wants;

static uint8_t request_buf[sizeof(struct serial_request) + SERIAL_DATA_MAX];
static uint8_t reply_buf[sizeof(struct serial_reply) + SERIAL_DATA_MAX];

static int uart_init(void)
{
    /* Is there a UART at all? An empty port reads back 0xFF. */
    outb(COM2 + REG_SCR, 0xA5);
    if (inb(COM2 + REG_SCR) != 0xA5)
        return -1;

    outb(COM2 + REG_IER, 0x00);         /* no interrupts while we set up */
    outb(COM2 + REG_LCR, 0x80);         /* DLAB: the next two bytes are the divisor */
    outb(COM2 + REG_DATA, 0x01);        /* 115200 / 1 = 115200 baud */
    outb(COM2 + REG_IER, 0x00);
    outb(COM2 + REG_LCR, 0x03);         /* 8 data bits, no parity, 1 stop bit */
    outb(COM2 + REG_FCR, 0xC7);         /* FIFOs on and cleared, IRQ at 14 bytes or a pause */
    outb(COM2 + REG_MCR, 0x0B);         /* DTR, RTS, and OUT2: on a PC, OUT2 gates the IRQ line */
    while (inb(COM2 + REG_LSR) & LSR_DATA_READY)
        (void)inb(COM2 + REG_DATA);     /* throw away anything stale */
    outb(COM2 + REG_IER, 0x01);         /* IRQ when data has arrived */
    return 0;
}

/* The IRQ: move every received byte into the buffer. Reading the data
   register is what the UART waits for before it signals again. */
static void receive_bytes(void)
{
    while (inb(COM2 + REG_LSR) & LSR_DATA_READY) {
        uint8_t byte = inb(COM2 + REG_DATA);
        if (rx_count == RX_SIZE) {
            rx_dropped++;
            continue;
        }
        rx[(rx_head + rx_count) % RX_SIZE] = byte;
        rx_count++;
    }
}

/* Sending: wait until the UART can take a byte, then give it one. At
   115200 baud that is about 87 microseconds per byte. */
static void send_bytes(const uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        while (!(inb(COM2 + REG_LSR) & LSR_THR_EMPTY))
            ;
        outb(COM2 + REG_DATA, data[i]);
    }
}

/* Answer the waiting reader, if there is one and there are bytes. */
static void serve_reader(void)
{
    if (!reader || rx_count == 0)
        return;
    struct serial_reply *rp = (struct serial_reply *)reply_buf;
    uint8_t *out = reply_buf + sizeof(*rp);
    uint32_t n = rx_count < reader_wants ? rx_count : reader_wants;
    for (uint32_t i = 0; i < n; i++)
        out[i] = rx[(rx_head + i) % RX_SIZE];
    rx_head = (rx_head + n) % RX_SIZE;
    rx_count -= n;
    rp->status = n;
    sys_reply(reader, reply_buf, sizeof(*rp) + n);
    reader = 0;
}

static void handle_call(uint64_t client, uint64_t len)
{
    struct serial_request *rq = (struct serial_request *)request_buf;
    struct serial_reply *rp = (struct serial_reply *)reply_buf;
    uint64_t data_len = len > sizeof(*rq) ? len - sizeof(*rq) : 0;

    if (len < sizeof(*rq)) {
        rp->status = RAT_EINVAL;
    } else if (rq->op == SERIAL_WRITE) {
        uint32_t n = rq->length <= data_len ? rq->length : (uint32_t)data_len;
        send_bytes(request_buf + sizeof(*rq), n);
        rp->status = n;
    } else if (rq->op == SERIAL_READ) {
        if (reader) {
            rp->status = RAT_EFULL;     /* one reader at a time */
        } else {
            /* No reply now: the client stays blocked until bytes arrive. */
            reader = client;
            reader_wants = rq->length < SERIAL_DATA_MAX ? rq->length : SERIAL_DATA_MAX;
            if (reader_wants == 0)
                reader_wants = 1;
            serve_reader();             /* ...unless they are already here */
            return;
        }
    } else {
        rp->status = RAT_EINVAL;
    }
    sys_reply(client, reply_buf, sizeof(*rp));
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    if (uart_init() < 0) {
        print("no UART at COM2: nothing to drive\n");
        return 1;
    }
    if (sys_register("serial") < 0) {
        print("cannot register the name 'serial'\n");
        return 2;
    }
    print("serial driver ready: COM2 (ports 0x2F8-0x2FF, IRQ 3), 115200 8N1\n");

    for (;;) {
        uint64_t len;
        int64_t client = sys_accept_or_message(request_buf, sizeof(request_buf), &len);

        if (client == RAT_EMSG) {
            struct rat_message msg;
            int64_t from = sys_receive(&msg);
            if (from == RAT_KERNEL_PID && msg.type == RAT_MSG_IRQ) {
                receive_bytes();
                sys_irq_ack(COM2_IRQ);
                serve_reader();
            }
            continue;
        }
        if (client > 0)
            handle_call((uint64_t)client, len);
    }
}
