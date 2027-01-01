/*
 * wav-check - record's WAV header and samples (src/user/apps/record/wav.c) on
 * this machine: make wav-check.
 */
#include <math.h>
#include <stdio.h>
#include "../../src/user/apps/record/wav.c"

static int checks, failures;

static void check(int ok, const char *what)
{
    printf("wav-check: %s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    failures += !ok;
}

static uint32_t get(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

int main(void)
{
    /* As ffmpeg and sox write it: a tenth of a second at 48 kHz, stereo. */
    static const uint8_t known[WAV_HEADER] = {
        'R','I','F','F', 0x24,0x4B,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
        0x80,0xBB,0,0, 0,0xEE,2,0, 4,0, 16,0, 'd','a','t','a', 0,0x4B,0,0 };
    uint8_t h[WAV_HEADER + 4];
    memset(h, 0xAA, sizeof h);
    struct wav_format f = { 2, 48000, 16 };
    wav_header(h, &f, 4800 * 4);
    check(!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4), "RIFF and WAVE");
    check(!memcmp(h + 12, "fmt ", 4) && get(h + 16, 4) == 16, "fmt, 16 bytes");
    check(!memcmp(h + 36, "data", 4), "data");
    check(get(h + 40, 4) == 19200 && get(h + 4, 4) == 19236, "both sizes");
    check(!memcmp(h, known, WAV_HEADER), "every byte as in a known file");
    check(h[44] == 0xAA, "nothing written behind it");

    f = (struct wav_format){ 1, 44100, 24 };
    wav_header(h, &f, 3 * 101);
    check(get(h + 20, 2) == 1 && get(h + 22, 2) == 1 && get(h + 34, 2) == 24, "24 bits, one channel");
    check(get(h + 24, 4) == 44100 && get(h + 28, 4) == 132300 && get(h + 32, 2) == 3, "its rate, bytes a second, a frame");
    check(get(h + 40, 4) == 303 && get(h + 4, 4) == 340, "an odd size: one byte more follows");
    f = (struct wav_format){ 32, 192000, 32 };
    wav_header(h, &f, WAV_MAX);
    check(get(h + 20, 2) == 3 && get(h + 22, 2) == 32 && get(h + 32, 2) == 128, "float: format 3");
    check(get(h + 28, 4) == 24576000 && get(h + 40, 4) == WAV_MAX && get(h + 4, 4) == WAV_MAX + 36, "big numbers");
    f = (struct wav_format){ 2, 48000, 16 };
    wav_header(h, &f, 0);
    check(get(h + 40, 4) == 0 && get(h + 4, 4) == 36, "an empty file");

    const float in[] = { 0, 0.5f, -0.5f, 1, -1, 2, -2, NAN, 1.0f / 32768, -1.0f / 32768 };
    const int32_t w16[] = { 0, 16384, -16384, 32767, -32768, 32767, -32768, 0, 1, -1 };
    uint8_t out[40];
    int ok = wav_samples(out, &f, in, 10) == 20;
    for (int i = 0; i < 10; i++)
        ok &= (int16_t)get(out + 2 * i, 2) == w16[i];
    check(ok, "samples, 16 bits");
    f.bits = 24;
    const int32_t w24[] = { 0, 4194304, -4194304, 8388607, -8388608, 8388607, -8388608, 0, 256, -256 };
    ok = wav_samples(out, &f, in, 10) == 30;
    for (int i = 0; i < 10; i++)
        ok &= (int32_t)(get(out + 3 * i, 3) << 8) >> 8 == w24[i];
    check(ok, "samples, 24 bits");
    f.bits = 32;
    check(wav_samples(out, &f, in, 10) == 40 && !memcmp(out, in, 40), "samples, float");

    printf("wav-check: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
