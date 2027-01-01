/*
 * keyecho - shows what the input service sends: for trying an input driver.
 *
 * Not started at boot. inputd has one listener and that is the display
 * server (rat/input.h), so this only works as root where none runs.
 *
 * Collects typed characters and prints the whole line when Enter is
 * pressed. (Echoing each character as it is typed needs a terminal that
 * owns the screen: that is the pseudo-terminal service, later.) Mouse
 * movement is added up into a pointer position; button presses are
 * reported with it.
 */

#include "rat.h"
#include <rat/input.h>

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    int64_t input = sys_lookup("input");
    for (int tries = 0; input < 0 && tries < 100; tries++) {
        sys_sleep(10);
        input = sys_lookup("input");
    }
    if (input < 0) {
        print("no input driver\n");
        return 1;
    }

    struct input_feed listen = { .kind = INPUT_LISTEN };
    int64_t status = RAT_EIO;
    sys_call((uint64_t)input, &listen, sizeof listen, &status, sizeof status);
    if (status != 0) {
        print("keyecho: the input service refused: the display server has the keyboard\n");
        return 1;
    }
    print("type a line and press Enter (mouse clicks are reported too)\n");

    char line[64];
    size_t len = 0;
    int x = 0, y = 0;
    uint8_t buttons = 0;

    for (;;) {
        struct rat_message msg;
        int64_t from = sys_receive(&msg);
        if (from != input)
            continue;               /* only the driver may send us input */

        if (msg.type == INPUT_MOUSE) {
            struct input_mouse ev;
            memcpy(&ev, msg.data, sizeof(ev));
            x += ev.dx;
            y += ev.dy;
            uint8_t pressed = ev.buttons & ~buttons;
            if (pressed & INPUT_BUTTON_LEFT)
                rat_printf("left click at (%d, %d)\n", x, y);
            if (pressed & INPUT_BUTTON_RIGHT)
                rat_printf("right click at (%d, %d)\n", x, y);
            buttons = ev.buttons;
            continue;
        }
        if (msg.type != INPUT_KEY)
            continue;

        struct input_key ev;
        memcpy(&ev, msg.data, sizeof(ev));
        if (!ev.pressed || !ev.ascii)
            continue;

        if (ev.ascii == '\n') {
            line[len] = '\0';
            rat_printf("you typed: \"%s\"\n", line);
            len = 0;
        } else if (ev.ascii == '\b') {
            if (len)
                len--;
        } else if (len < sizeof(line) - 1) {
            line[len++] = ev.ascii;
        }
    }
}
