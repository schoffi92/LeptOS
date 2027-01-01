/*
 * play - play a sound file through the playback service.
 *
 *   play [-v volume] [-r] file  volume 0..256 (default 256 = as recorded);
 *                               -r: backwards (the logout sound)
 *
 * The file is decoded by libaudiodec.so (lib/audiodec.h): WAV, MP3, FLAC
 * (plain or in Ogg) and Ogg Vorbis, told apart by their first bytes, not
 * by the file name. It is streamed in pieces, so it can be long
 * (backwards, it is read whole first: up to REVERSE_MAX_S seconds). Files
 * with more than two channels play their first two.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "audio.h"
#include "audiodec.h"

#define CHUNK 4096                      /* frames per read */
#define REVERSE_MAX_S 60                /* -r: the longest file it reads whole */

static int16_t in[CHUNK * AUDIODEC_MAX_CHANNELS], out[CHUNK * 2];

/* Keep the first one or two channels of n frames: in -> out. */
static void pick_channels(uint64_t n, uint32_t in_ch, uint32_t out_ch)
{
    for (uint64_t i = 0; i < n; i++)
        for (uint32_t c = 0; c < out_ch; c++)
            out[i * out_ch + c] = in[i * in_ch + c];
}

/* Read the whole file (up to REVERSE_MAX_S seconds), then hand it to the
   stream last frame first. Returns the frames played; 0 if it was empty,
   too long, or memory ran out. */
static uint64_t play_backwards(struct audiodec *d, const struct audiodec_info *info,
                               struct audio_stream *s, uint32_t out_ch)
{
    uint64_t max = (uint64_t)REVERSE_MAX_S * info->rate;
    uint64_t have = 0, cap = 0;
    int16_t *all = NULL;
    for (;;) {
        uint64_t got = audiodec_read_s16(d, in, CHUNK);
        if (got == 0)
            break;
        if (have + got > max) {
            fprintf(stderr, "play: -r: longer than %d s\n", REVERSE_MAX_S);
            free(all);
            return 0;
        }
        while (have + got > cap) {
            cap = cap ? cap * 2 : 65536;
            int16_t *more = realloc(all, cap * out_ch * sizeof *all);
            if (!more) {
                fprintf(stderr, "play: -r: out of memory\n");
                free(all);
                return 0;
            }
            all = more;
        }
        pick_channels(got, info->channels, out_ch);
        memcpy(all + have * out_ch, out, got * out_ch * sizeof *all);
        have += got;
    }
    for (uint64_t end = have; end > 0; ) {         /* last frame first */
        uint32_t n = end > CHUNK ? CHUNK : (uint32_t)end;
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t c = 0; c < out_ch; c++)
                out[i * out_ch + c] = all[(end - 1 - i) * out_ch + c];
        if (audio_write(s, out, n) < n) {
            fprintf(stderr, "play: the playback service has gone\n");
            break;
        }
        end -= n;
    }
    free(all);
    printf("play: %u frames played backwards\n", (uint32_t)have);
    return have;
}

int main(int argc, char **argv)
{
    int volume = AUDIO_VOLUME_UNITY;
    int a = 1;
    int reverse = 0;
    for (;;) {
        if (a + 1 < argc && strcmp(argv[a], "-v") == 0) {
            volume = atoi(argv[a + 1]);
            a += 2;
        } else if (a < argc && strcmp(argv[a], "-r") == 0) {
            reverse = 1;
            a++;
        } else {
            break;
        }
    }
    if (a >= argc) {
        fprintf(stderr, "usage: play [-v volume] [-r] file.wav|.mp3|.flac|.ogg\n");
        return 2;
    }
    const char *path = argv[a];

    int err;
    struct audiodec *d = audiodec_open(path, &err);
    if (!d) {
        fprintf(stderr, "play: %s: %s\n", path, audiodec_strerror(err));
        return 1;
    }
    struct audiodec_info info;
    audiodec_info(d, &info);
    uint32_t out_ch = info.channels >= 2 ? 2 : 1;
    if (info.rate < AUDIO_RATE_MIN || info.rate > AUDIO_RATE_MAX) {
        fprintf(stderr, "play: %s: %u Hz cannot be played\n", path, info.rate);
        audiodec_close(d);
        return 1;
    }

    struct audio_stream s;
    int st = audio_open(&s, info.rate, out_ch, "play");
    if (st < 0) {
        fprintf(stderr, "play: cannot open a stream (%d): %s\n", st,
                st == -5 ? "no playback service" : "refused");
        audiodec_close(d);
        return 1;
    }
    audio_set_volume(&s, (uint32_t)volume);

    printf("play: %s: %s, %u Hz, %u-bit, %u channel%s", path, info.format, info.rate, info.bits,
           info.channels, info.channels == 1 ? "" : "s");
    if (info.frames)
        printf(", %u.%02u s", (uint32_t)(info.frames / info.rate),
               (uint32_t)(info.frames % info.rate * 100 / info.rate));
    printf("\n");

    uint64_t played;
    if (reverse) {
        played = play_backwards(d, &info, &s, out_ch);
    } else {
        played = 0;
        uint64_t got;
        while ((got = audiodec_read_s16(d, in, CHUNK)) > 0) {
            pick_channels(got, info.channels, out_ch);
            if (audio_write(&s, out, (uint32_t)got) < (int64_t)got) {
                fprintf(stderr, "play: the playback service has gone\n");
                audiodec_close(d);
                audio_close(&s);
                return 1;
            }
            played += got;
        }
        printf("play: %u frames played\n", (uint32_t)played);
    }
    audiodec_close(d);
    audio_drain(&s, 30000);
    audio_close(&s);
    return played ? 0 : 1;
}
