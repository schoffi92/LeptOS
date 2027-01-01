/*
 * clear - clear the terminal: the cursor home, the screen erased (and, as
 * xterm's clear, the scrollback with it: ESC [3J, which a terminal that
 * keeps none ignores).
 */

#include <stdio.h>

int main(void)
{
    fputs("\033[H\033[2J\033[3J", stdout);
    return 0;
}
