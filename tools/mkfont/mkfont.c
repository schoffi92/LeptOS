/*
 * mkfont - write LeptOS's compiled font4x8 out as a .rfn font file.
 *
 *   mkfont <out.rfn> <plain|bold>
 *
 * "plain" is font4x8 unchanged. "bold" smears each glyph one pixel to the
 * right (bits | bits >> 1), which thickens every stroke into the gap column --
 * a genuinely different, in-house font with no font4x8's 4x8 cell kept, so the
 * terminal's 8x16 cell (font at scale 2) does not change.
 *
 * Runs on the build host, not LeptOS.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <rat/font4x8.h>
#include <rat/rfn.h>

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <out.rfn> <plain|bold>\n", argv[0]);
        return 2;
    }
    int bold = strcmp(argv[2], "bold") == 0;
    if (!bold && strcmp(argv[2], "plain") != 0) {
        fprintf(stderr, "mkfont: style must be plain or bold\n");
        return 2;
    }

    FILE *f = fopen(argv[1], "wb");
    if (!f) { perror("mkfont: open"); return 1; }

    struct rfn_header h = {
        .magic = { RFN_MAGIC0, RFN_MAGIC1, RFN_MAGIC2, RFN_MAGIC3 },
        .width = FONT_WIDTH, .height = FONT_HEIGHT, .first = 32, .count = CHARSET_COUNT,
    };
    if (fwrite(&h, sizeof h, 1, f) != 1) { perror("mkfont: write"); return 1; }

    for (int i = 0; i < CHARSET_COUNT; i++)          /* rat/charset.h's order */
        for (int row = 0; row < FONT_HEIGHT; row++) {
            uint8_t n = font4x8_row_cp(charset_codepoint(i), row); /* bits 3..1 of the low nibble */
            if (bold)
                n |= (uint8_t)(n >> 1);                 /* widen each stroke rightward */
            uint8_t byte = (uint8_t)(n << 4);           /* MSB = leftmost pixel */
            if (fwrite(&byte, 1, 1, f) != 1) { perror("mkfont: write"); return 1; }
        }

    if (fclose(f) != 0) { perror("mkfont: close"); return 1; }
    printf("mkfont: wrote %s (%s, %dx%d)\n", argv[1], argv[2], FONT_WIDTH, FONT_HEIGHT);
    return 0;
}
