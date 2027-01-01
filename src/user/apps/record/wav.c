#include <string.h>

#include "wav.h"

/* A number into the file: the lowest byte first. */
static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

/*
 * The 44 bytes, by their place in h:
 *
 *    0  "RIFF"
 *    4  32 bits: how many bytes follow this number: 36 + bytes, and 1 more
 *       if `bytes` is odd (the file then ends with a byte 0)
 *    8  "WAVE"
 *   12  "fmt "   (with a space: names have four letters)
 *   16  32 bits: 16, the size of this part
 *   20  16 bits: 1 for whole numbers, 3 for float (f->bits is 32)
 *   22  16 bits: channels
 *   24  32 bits: rate
 *   28  32 bits: bytes a second
 *   32  16 bits: bytes a frame, that is one sample of every channel
 *   34  16 bits: bits of a sample
 *   36  "data"
 *   40  32 bits: bytes
 *
 * put16 and put32 write the numbers, memcpy(h, "RIFF", 4) a name.
 */
void wav_header(uint8_t h[WAV_HEADER], const struct wav_format *f, uint32_t bytes)
{
    uint32_t frame = f->channels * f->bits / 8;
    memcpy(h, "RIFF", 4);
    put32(h + 4, 36 + bytes + (bytes & 1));
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    put32(h + 16, 16);
    put16(h + 20, f->bits == 32 ? 3 : 1);
    put16(h + 22, f->channels);
    put32(h + 24, f->rate);
    put32(h + 28, f->rate * frame);
    put16(h + 32, frame);
    put16(h + 34, f->bits);
    memcpy(h + 36, "data", 4);
    put32(h + 40, bytes);
}

/* v * full, rounded, within a whole number's reach. */
static int32_t whole(float v, float full)
{
    v *= full;
    if (v != v)
        return 0;                       /* not a number */
    if (v >= full - 1)
        return (int32_t)(full - 1);
    if (v <= -full)
        return (int32_t)-full;
    return (int32_t)(v < 0 ? v - 0.5f : v + 0.5f);
}

size_t wav_samples(uint8_t *out, const struct wav_format *f, const float *in, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (f->bits == 16) {
            put16(out + 2 * i, (uint32_t)whole(in[i], 32768));
        } else if (f->bits == 24) {
            uint32_t v = (uint32_t)whole(in[i], 8388608);
            put16(out + 3 * i, v);
            out[3 * i + 2] = (uint8_t)(v >> 16);
        } else {
            memcpy(out + 4 * i, &in[i], 4);
        }
    }
    return n * f->bits / 8;
}
