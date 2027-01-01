/*
 * serecho - a tiny terminal on the serial line (COM2).
 *
 * Echoes what is typed, like a terminal does, and answers every line.
 * The lines also go to the console, to show they arrived.
 */

#include "rat.h"
#include <rat/serial.h>

static uint64_t serial;

static struct {
    struct serial_request rq;
    uint8_t data[256];
} out;

static struct {
    struct serial_reply rp;
    uint8_t data[64];
} in;

static void serial_write(const char *s, uint32_t len)
{
    out.rq = (struct serial_request){ .op = SERIAL_WRITE, .length = len };
    memcpy(out.data, s, len);
    struct serial_reply rp;
    sys_call(serial, &out, sizeof(out.rq) + len, &rp, sizeof(rp));
}

static void serial_print(const char *s)
{
    serial_write(s, (uint32_t)strlen(s));
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    int64_t s = sys_lookup("serial");
    for (int tries = 0; s < 0 && tries < 100; tries++) {
        sys_sleep(10);
        s = sys_lookup("serial");
    }
    if (s < 0) {
        print("no serial driver\n");
        return 1;
    }
    serial = (uint64_t)s;
    serial_print("\r\nLeptOS serial echo. Type a line:\r\n> ");

    char line[128];
    uint32_t len = 0;
    for (;;) {
        struct serial_request rq = { .op = SERIAL_READ, .length = sizeof(in.data) };
        int64_t n = sys_call(serial, &rq, sizeof(rq), &in, sizeof(in));
        if (n < (int64_t)sizeof(in.rp) || in.rp.status <= 0)
            continue;

        for (int64_t i = 0; i < in.rp.status; i++) {
            char c = (char)in.data[i];
            if (c == '\r' || c == '\n') {
                if (len == 0)
                    continue;
                line[len] = '\0';
                rat_printf("received from COM2: \"%s\"\n", line);

                char reply[180];
                int r = rat_snprintf(reply, sizeof(reply), "\r\necho: %s\r\n> ", line);
                serial_write(reply, (uint32_t)r);
                len = 0;
            } else if (c == 0x7F || c == '\b') {
                if (len) {
                    len--;
                    serial_print("\b \b");      /* erase on the other side */
                }
            } else if (len < sizeof(line) - 1) {
                line[len++] = c;
                serial_write(&c, 1);            /* echo, like a terminal */
            }
        }
    }
}
