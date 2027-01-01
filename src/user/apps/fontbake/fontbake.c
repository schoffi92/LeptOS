/*
 * fontbake - rasterize a TrueType font into an RFN2 bitmap font file.
 *
 *   fontbake <font.ttf> <pixels> <advance> <out.rfn2>
 *
 * advance: 0 = proportional; otherwise every glyph is centred in a cell that
 * wide (a monospace font, e.g. 8 for the terminal's 8x16 cell).
 *
 * A POSIX app because the rasterizer (lib/ttf, stb_truetype) needs floating
 * point and a heap; anything that can read an RFN2 file (gfx_load_font, in
 * native programs too) can then use the result. gfx_pick_font runs it when
 * the font dialog returns a .ttf.
 */

#include <stdio.h>
#include <stdlib.h>
#include "ttf.h"

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: fontbake <font.ttf> <pixels> <advance> <out.rfn2>\n"
                        "       advance 0 = proportional\n");
        return 2;
    }
    int px = atoi(argv[2]), adv = atoi(argv[3]);
    if (px < 6 || px > 96 || adv < 0 || adv > 64) {
        fprintf(stderr, "fontbake: pixels must be 6..96 and advance 0..64\n");
        return 2;
    }
    if (ttf_bake(argv[1], px, adv, argv[4]) != 0) {
        fprintf(stderr, "fontbake: cannot bake %s\n", argv[1]);
        return 1;
    }
    return 0;
}
