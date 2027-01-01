/*
 * audiotest - a boot self-test for the playback service (audiod).
 *
 * It plays known signals and checks audiod's peak meter (the loudest mixed
 * sample since the last AUDIO_INFO), which says what the mixer computed:
 *
 *   1. a 440 Hz sine, amplitude 8000, mono at 22050 Hz: resampled to the
 *      device rate, the peak must stay close to 8000 (never above);
 *   2. the same at stream volume 128 (half): close to 4000;
 *   3. master volume 128 with a constant 20000: exactly 10000;
 *   4. two streams of constant 20000 at once: 40000 clamps to 32767;
 *   5. app volumes: one set before a stream of that name opens applies to
 *      it, one changed while it plays applies at once, AUDIO_LIST reports
 *      it with its peak, and AUDIO_RESET forgets it;
 *   6. the driver takes frames at the device rate (about 48000 a second);
 *   7. every stream is closed again at the end.
 *
 * Any driver will do; on a VM without a sound card that is the null driver.
 */

#include <rat/audio.h>
#include "audio.h"
#include "rat.h"

static int failures;

static void check(int ok, const char *what, uint32_t got)
{
    rat_printf("audiotest: %s %s (got %u)\n", ok ? "PASS" : "FAIL", what, got);
    if (!ok)
        failures++;
}

/* sin(2*pi*k/n) without a maths library: a 64-step table of one quarter,
   built once with the recurrence s(k+1) = 2cos(d) s(k) - s(k-1). */
static int16_t sine_table[256];

static void build_sine(int16_t amplitude)
{
    /* 2cos(2*pi/256) to double precision. */
    const double two_cos = 2.0 * 0.99969881869620424;
    double prev = 0.0, cur = 0.024541228522912288;  /* sin(0), sin(2*pi/256) */
    sine_table[0] = 0;
    for (int k = 1; k < 256; k++) {
        sine_table[k] = (int16_t)(cur * amplitude + (cur >= 0 ? 0.5 : -0.5));
        double next = two_cos * cur - prev;
        prev = cur;
        cur = next;
    }
}

static int16_t buf[2 * 1024];

/* Play `frames` frames of a 440 Hz sine (mono, at `rate`). */
static void play_sine(struct audio_stream *s, uint32_t rate, uint32_t frames)
{
    uint64_t phase = 0;                                  /* 32.32, in table steps */
    uint64_t step = ((uint64_t)440 * 256 << 32) / rate;
    uint32_t done = 0;
    while (done < frames) {
        uint32_t n = frames - done < 1024 ? frames - done : 1024;
        for (uint32_t i = 0; i < n; i++) {
            buf[i] = sine_table[(phase >> 32) & 255];
            phase += step;
        }
        audio_write(s, buf, n);
        done += n;
    }
}

static void fill_const(int16_t v, uint32_t samples)
{
    for (uint32_t i = 0; i < samples; i++)
        buf[i] = v;
}

static uint32_t take_peak(void)
{
    struct audio_info info;
    if (audio_get_info(&info) < 0)
        return 0xFFFFFFFF;
    return info.peak;
}

int main(void)
{
    struct audio_info info;
    memset(&info, 0, sizeof info);
    for (int i = 0; i < 300; i++) {                 /* wait for audiod and a driver */
        if (audio_get_info(&info) == 0 && info.device[0])
            break;
        sys_sleep(10);
    }
    if (!info.device[0]) {
        print("audiotest: FAIL no playback service or no driver\n");
        return 1;
    }
    rat_printf("audiotest: driver '%s' at %u Hz\n", info.device, info.rate);

    struct audio_stream a, b;
    build_sine(8000);

    /* 1. Resampled sine. */
    take_peak();
    if (audio_open(&a, 22050, 1, "audiotest") < 0) {
        print("audiotest: FAIL could not open a stream\n");
        return 1;
    }
    play_sine(&a, 22050, 22050 / 4);                 /* a quarter second */
    audio_drain(&a, 3000);
    uint32_t p = take_peak();
    check(p >= 7900 && p <= 8000, "sine 22050 Hz mono resampled, peak ~8000", p);

    /* 2. Stream volume. */
    audio_set_volume(&a, 128);
    play_sine(&a, 22050, 22050 / 4);
    audio_drain(&a, 3000);
    p = take_peak();
    check(p >= 3940 && p <= 4000, "stream volume 128, peak ~4000", p);
    audio_close(&a);

    /* 3. Master volume. */
    audio_set_master(128);
    audio_open(&a, 48000, 2, "audiotest");
    fill_const(20000, 2 * 1024);
    for (int k = 0; k < 8; k++)
        audio_write(&a, buf, 1024);
    audio_drain(&a, 3000);
    p = take_peak();
    check(p == 10000, "master volume 128 on 20000, peak 10000", p);
    audio_set_master(AUDIO_VOLUME_UNITY);

    /* 4. Two streams mixed: written in turns so they overlap in time. */
    audio_open(&b, 48000, 2, "audiotest2");
    for (int k = 0; k < 8; k++) {
        audio_write(&a, buf, 512);
        audio_write(&b, buf, 512);
    }
    audio_drain(&a, 3000);
    audio_drain(&b, 3000);
    p = take_peak();
    check(p == 32767, "two streams of 20000 clamp to 32767", p);
    audio_get_info(&info);
    check(info.streams == 2, "two streams open", info.streams);
    audio_close(&a);
    audio_close(&b);

    /* 5. App volumes. */
    struct audio_list list;
    check(audio_set_app_volume("audiotest", 128) == 0, "app volume set", 0);
    audio_open(&a, 22050, 1, "audiotest");
    play_sine(&a, 22050, 22050 / 4);
    audio_drain(&a, 3000);
    p = take_peak();
    check(p >= 3940 && p <= 4000, "app volume 128 set before open, peak ~4000", p);
    audio_set_app_volume("audiotest", 64);
    audio_list_apps(&list);                         /* the peaks start again */
    play_sine(&a, 22050, 22050 / 4);
    audio_drain(&a, 3000);
    p = take_peak();
    check(p >= 1960 && p <= 2000, "app volume 64 while playing, peak ~2000", p);
    int st = audio_list_apps(&list);
    int found = -1;
    for (uint32_t i = 0; st == 0 && i < list.count; i++)
        if (!strcmp(list.app[i].name, "audiotest"))
            found = (int)i;
    check(found >= 0 && list.app[found].volume == 64 && list.app[found].streams == 1,
          "listed with volume 64 and one stream", found >= 0 ? list.app[found].volume : 0);
    check(found >= 0 && list.app[found].peak >= 1960 && list.app[found].peak <= 2000,
          "listed peak ~2000", found >= 0 ? list.app[found].peak : 0);
    audio_set_master(200);
    audio_reset_volumes();
    audio_list_apps(&list);
    found = -1;
    for (uint32_t i = 0; i < list.count; i++)
        if (!strcmp(list.app[i].name, "audiotest"))
            found = (int)i;
    check(found >= 0 && list.app[found].volume == AUDIO_VOLUME_UNITY && list.master_volume == AUDIO_VOLUME_UNITY,
          "reset: app and master back to unity", list.master_volume);
    audio_close(&a);

    /* 6. Pace: the driver plays at its rate. */
    audio_get_info(&info);
    uint64_t f0 = info.frames_played;
    int64_t t0 = sys_clock();
    sys_sleep(500);
    audio_get_info(&info);
    uint64_t df = info.frames_played - f0;
    uint64_t ms = (uint64_t)(sys_clock() - t0) / 1000000;
    uint32_t rate = ms ? (uint32_t)(df * 1000 / ms) : 0;
    check(rate > info.rate * 8 / 10 && rate < info.rate * 12 / 10,
          "driver pace within 20% of the device rate", rate);

    /* 7. Clean up. */
    check(info.streams == 0, "all streams closed", info.streams);
    check(info.xruns == 0, "no device-ring underruns", info.xruns);

    rat_printf("audiotest: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
