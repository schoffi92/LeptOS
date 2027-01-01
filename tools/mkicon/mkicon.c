/*
 * mkicon - bake a 48x48 desktop icon as an uncompressed 24-bit BMP.
 *
 *   mkicon <out.bmp> <RRGGBB> <char>
 *
 * A flat tile of the given colour with a lighter border and a big white
 * letter (the built-in font4x8, scaled up) centred on it. Small and ugly on
 * purpose -- it exists so the desktop's Icon= loader has real image files to
 * draw; nicer art can replace the .bmp files later without any code change.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <rat/font4x8.h>

#define SZ 48

static uint8_t img[SZ][SZ][3];          /* [y][x] = B,G,R */

static void put(int x, int y, uint32_t rgb)
{
    if (x < 0 || y < 0 || x >= SZ || y >= SZ)
        return;
    img[y][x][0] = rgb & 0xFF;
    img[y][x][1] = (rgb >> 8) & 0xFF;
    img[y][x][2] = (rgb >> 16) & 0xFF;
}

static void put_u16(FILE *f, uint16_t v) { fputc(v & 0xFF, f); fputc(v >> 8, f); }
static void put_u32(FILE *f, uint32_t v)
{
    fputc(v & 0xFF, f); fputc((v >> 8) & 0xFF, f);
    fputc((v >> 16) & 0xFF, f); fputc((v >> 24) & 0xFF, f);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: mkicon <out.bmp> <RRGGBB> <char>\n");
        return 1;
    }
    uint32_t bg = (uint32_t)strtoul(argv[2], NULL, 16) & 0xFFFFFF;
    char ch = argv[3][0];

    /* A slightly lighter border, the body flat. */
    uint32_t border = ((((bg >> 16) & 0xFF) + 48 > 255 ? 255 : ((bg >> 16) & 0xFF) + 48) << 16) |
                      ((((bg >> 8) & 0xFF) + 48 > 255 ? 255 : ((bg >> 8) & 0xFF) + 48) << 8) |
                      (((bg & 0xFF) + 48 > 255 ? 255 : (bg & 0xFF) + 48));
    for (int y = 0; y < SZ; y++)
        for (int x = 0; x < SZ; x++)
            put(x, y, (x < 2 || y < 2 || x >= SZ - 2 || y >= SZ - 2) ? border : bg);

    /* The letter: font4x8 is 3 used columns x 8 rows, scaled 5x and centred. */
    const int scale = 5, gw = 3 * scale, gh = 8 * scale;
    int ox = (SZ - gw) / 2, oy = (SZ - gh) / 2;
    for (int gy = 0; gy < 8; gy++) {
        uint8_t row = font4x8_row(ch, gy);
        for (int gx = 0; gx < 3; gx++)
            if (row & (0x8 >> gx))
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++)
                        put(ox + gx * scale + sx, oy + gy * scale + sy, 0xFFFFFF);
    }

    FILE *f = fopen(argv[1], "wb");
    if (!f) { perror("mkicon"); return 1; }
    uint32_t rowsz = SZ * 3;             /* 144, already a multiple of 4 */
    uint32_t imgsz = rowsz * SZ;
    fputc('B', f); fputc('M', f);
    put_u32(f, 54 + imgsz);              /* file size */
    put_u32(f, 0);                       /* reserved */
    put_u32(f, 54);                      /* pixel data offset */
    put_u32(f, 40);                      /* DIB header size */
    put_u32(f, SZ); put_u32(f, SZ);      /* width, height (bottom-up) */
    put_u16(f, 1); put_u16(f, 24);       /* planes, bpp */
    put_u32(f, 0); put_u32(f, imgsz);    /* compression, image size */
    put_u32(f, 2835); put_u32(f, 2835);  /* 72 dpi */
    put_u32(f, 0); put_u32(f, 0);        /* palette */
    for (int y = SZ - 1; y >= 0; y--)    /* bottom-up rows */
        for (int x = 0; x < SZ; x++)
            fwrite(img[y][x], 1, 3, f);
    fclose(f);
    return 0;
}
