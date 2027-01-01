#pragma once

/*
 * A PNG of XRGB pixels, for the simulator's tests and screen captures: no
 * compression (deflate's stored blocks), so no zlib. Big, but always
 * right. Returns 0, or -1 if the file could not be written.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t simpng_crc(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static void simpng_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void simpng_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t head[8];
    simpng_be32(head, len);
    memcpy(head + 4, type, 4);
    fwrite(head, 1, 8, f);
    if (len)
        fwrite(data, 1, len, f);
    uint32_t crc = simpng_crc(simpng_crc(0, head + 4, 4), data, len);
    uint8_t c[4];
    simpng_be32(c, crc);
    fwrite(c, 1, 4, f);
}

static inline int simpng_write(const char *path, const uint32_t *px, int w, int h, int stride)
{
    size_t row = (size_t)w * 3 + 1, raw_len = row * (size_t)h;
    uint8_t *raw = malloc(raw_len);
    if (!raw)
        return -1;
    for (int y = 0; y < h; y++) {
        uint8_t *r = raw + row * (size_t)y;
        r[0] = 0;                               /* no filter */
        for (int x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * (size_t)stride + (size_t)x];
            r[1 + x * 3] = (uint8_t)(p >> 16);
            r[2 + x * 3] = (uint8_t)(p >> 8);
            r[3 + x * 3] = (uint8_t)p;
        }
    }
    /* zlib: a header, stored blocks of at most 65535 bytes, Adler-32. */
    size_t blocks = raw_len / 65535 + 1;
    uint8_t *z = malloc(raw_len + blocks * 5 + 6);
    if (!z) {
        free(raw);
        return -1;
    }
    size_t zn = 0;
    z[zn++] = 0x78;
    z[zn++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t at = 0; at < raw_len || at == 0;) {
        size_t n = raw_len - at < 65535 ? raw_len - at : 65535;
        z[zn++] = at + n == raw_len ? 1 : 0;
        z[zn++] = (uint8_t)n;
        z[zn++] = (uint8_t)(n >> 8);
        z[zn++] = (uint8_t)~n;
        z[zn++] = (uint8_t)(~n >> 8);
        memcpy(z + zn, raw + at, n);
        zn += n;
        for (size_t i = 0; i < n; i++) {
            a = (a + raw[at + i]) % 65521;
            b = (b + a) % 65521;
        }
        at += n;
        if (n == 0)
            break;
    }
    simpng_be32(z + zn, b << 16 | a);
    zn += 4;
    free(raw);

    FILE *f = fopen(path, "wb");
    if (!f) {
        free(z);
        return -1;
    }
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13] = { 0 };
    simpng_be32(ihdr, (uint32_t)w);
    simpng_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;                                /* 8 bits */
    ihdr[9] = 2;                                /* RGB */
    simpng_chunk(f, "IHDR", ihdr, 13);
    simpng_chunk(f, "IDAT", z, (uint32_t)zn);
    simpng_chunk(f, "IEND", NULL, 0);
    free(z);
    return fclose(f) == 0 ? 0 : -1;
}
