/*
 * window.c - a graphical program for TinyCC on LeptOS: a window with a
 * colour gradient and text, until it is closed or a key is pressed.
 *
 *   tcc -run -lgfx window.c
 *   tcc -o window window.c -lgfx && ./window
 */
#include <stdio.h>
#include <gfx.h>

int main(void)
{
    struct gfx_window w;
    if (gfx_open(&w, 360, 200, "Compiled by TinyCC") < 0) {
        printf("window: no display\n");
        return 1;
    }
    for (int y = 0; y < w.height; y++)
        for (int x = 0; x < w.width; x++)
            w.pixels[y * w.width + x] = (x * 255 / w.width) << 16 | (y * 255 / w.height) << 8 | 0x60;
    gfx_damage(&w, 0, 0, w.width, w.height);
    gfx_text(&w, 20, 30, "Hello from TinyCC!", 0xFFFFFF, 3);
    gfx_text(&w, 20, 80, "compiled on LeptOS, " __DATE__, 0xFFFF80, 2);
    gfx_show(&w);
    for (;;) {
        struct gfx_event ev;
        gfx_wait(&w, &ev);
        if (ev.type == WIN_EVENT_CLOSE || (ev.type == WIN_EVENT_KEY && ev.key.pressed))
            break;
    }
    gfx_close(&w);
    return 0;
}
