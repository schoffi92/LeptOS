#pragma once
#include <stddef.h>
#include <stdint.h>

/*
 * WAV files: a header of 44 bytes, then the samples, channel by channel for
 * each frame. All numbers are little-endian: the lowest byte first.
 */
#define WAV_HEADER 44
#define WAV_MAX    0xFFFFFF00u          /* bytes of samples: the sizes are 32-bit numbers */

struct wav_format {
    uint32_t channels;
    uint32_t rate;                      /* frames a second */
    uint32_t bits;                      /* 16 or 24: whole numbers; 32: float */
};

/* The header of a file with `bytes` bytes of samples. */
void wav_header(uint8_t h[WAV_HEADER], const struct wav_format *f, uint32_t bytes);

/* n samples (-1.0 to 1.0; more is cut off) as the file has them. Returns the
   bytes written to out: n * bits / 8. */
size_t wav_samples(uint8_t *out, const struct wav_format *f, const float *in, size_t n);
