/*
 * mkpcm - turns a PCM WAV file into raw sound for a game to stream.
 *
 *   mkpcm <in.wav> <out.raw> [rate]
 *
 * Reads a 16-bit PCM WAV of any sample rate and channel count, mixes it
 * down to mono, resamples it to `rate` (22050 by default; linear
 * interpolation, which is fine for music played through a small mixer) and
 * writes it as raw signed 16-bit little-endian samples: no header, so a
 * Lua script can read it in chunks and hand them straight to audio:write.
 *
 * If the WAV file is missing, it writes an empty file and warns: a clean
 * checkout without the (separately licensed) music still builds, and the
 * game then just has no menu music.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t le32(const unsigned char *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void die(const char *msg, const char *path) {
    fprintf(stderr, "mkpcm: %s: %s\n", path, msg);
    exit(1);
}

int main(int argc, char **argv) {
    if (argc < 3 || argc > 4) {
        fprintf(stderr, "usage: mkpcm <in.wav> <out.raw> [rate]\n");
        return 2;
    }
    const char *in_path = argv[1], *out_path = argv[2];
    long out_rate = argc == 4 ? strtol(argv[3], NULL, 10) : 22050;
    if (out_rate < 4000 || out_rate > 96000) die("bad output rate", argv[3]);

    FILE *out = fopen(out_path, "wb");
    if (!out) die("cannot create", out_path);
    FILE *in = fopen(in_path, "rb");
    if (!in) {
        fprintf(stderr, "mkpcm: warning: %s not found; writing an empty %s\n", in_path, out_path);
        fclose(out);
        return 0;
    }

    /* Read the whole file: the music is a few tens of megabytes at most. */
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    if (size < 44) die("too short for a WAV file", in_path);
    unsigned char *buf = malloc((size_t)size);
    if (!buf || fread(buf, 1, (size_t)size, in) != (size_t)size) die("cannot read", in_path);
    fclose(in);
    if (memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4)) die("not a RIFF WAVE file", in_path);

    /* Walk the chunks for "fmt " and "data". */
    unsigned channels = 0, bits = 0, format = 0;
    uint32_t rate = 0;
    const unsigned char *data = NULL;
    uint32_t data_len = 0;
    long pos = 12;
    while (pos + 8 <= size) {
        uint32_t len = le32(buf + pos + 4);
        const unsigned char *body = buf + pos + 8;
        if (len > (uint32_t)(size - pos - 8)) len = (uint32_t)(size - pos - 8);
        if (!memcmp(buf + pos, "fmt ", 4) && len >= 16) {
            format = le16(body);
            channels = le16(body + 2);
            rate = le32(body + 4);
            bits = le16(body + 14);
            if (format == 0xFFFE && len >= 26) format = le16(body + 24);   /* WAVE_FORMAT_EXTENSIBLE */
        } else if (!memcmp(buf + pos, "data", 4)) {
            data = body;
            data_len = len;
        }
        pos += 8 + len + (len & 1);
    }
    if (!data || !channels) die("no fmt or data chunk", in_path);
    if (format != 1 || bits != 16) die("only 16-bit PCM WAV files are supported", in_path);
    if (rate == 0) die("sample rate 0", in_path);

    /* Mix to mono floats. */
    size_t frames = data_len / (2u * channels);
    float *mono = malloc(frames * sizeof *mono + sizeof *mono);
    if (!mono) die("out of memory", in_path);
    for (size_t i = 0; i < frames; i++) {
        long sum = 0;
        for (unsigned c = 0; c < channels; c++)
            sum += (int16_t)le16(data + 2 * (i * channels + c));
        mono[i] = (float)sum / (float)channels;
    }
    mono[frames] = frames ? mono[frames - 1] : 0;

    /* Resample: each output sample interpolates between its two neighbours. */
    size_t out_frames = (size_t)((double)frames * out_rate / rate);
    double step = (double)rate / out_rate;
    for (size_t i = 0; i < out_frames; i++) {
        double src = i * step;
        size_t k = (size_t)src;
        double f = src - k;
        double v = mono[k] * (1 - f) + mono[k + 1] * f;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        int16_t s = (int16_t)(v < 0 ? v - 0.5 : v + 0.5);
        unsigned char b[2] = { (unsigned char)(s & 0xFF), (unsigned char)((uint16_t)s >> 8) };
        fwrite(b, 1, 2, out);
    }
    if (fclose(out)) die("cannot write", out_path);
    fprintf(stderr, "mkpcm: %s: %u Hz %u ch -> %ld Hz mono, %.1f s\n", in_path, rate, channels,
            out_rate, (double)out_frames / out_rate);
    free(mono);
    free(buf);
    return 0;
}
