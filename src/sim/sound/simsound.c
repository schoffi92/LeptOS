/*
 * simsound: the simulated machine's sound card, the PC's speakers (SDL 2).
 *
 * LeptOS's own audiod runs unchanged; simsound is the driver that attaches
 * to it, as a sound card driver does on LeptOS: it registers "sound",
 * asks audiod for the device ring (AUDIO_ATTACH, 48000 Hz stereo) and
 * plays what audiod mixes into it. SDL calls for sound from a thread of
 * its own (the "DMA"): that thread only copies from the ring and moves
 * read_pos. Our main thread tells audiod (AUDIO_MSG_CONSUMED), as a
 * driver's interrupt handler does, so audiod refills the ring at the pace
 * the PC plays it. System calls stay on the main thread.
 *
 * Without the PC's sound (no device; SDL_AUDIODRIVER=dummy in the tests
 * keeps the pace and plays nothing) we pace by the clock, as audnull does.
 */
#include <SDL.h>
#include <stdio.h>
#include <string.h>

#include <rat/audio.h>
#include "rat.h"

#define RATE      48000
#define PERIOD_MS 5

static struct audio_ring *ring;
static uint32_t frames;                 /* audiod's answer, not the ring header */
static uint64_t taken;                  /* = our read_pos */
static SDL_atomic_t periods;            /* callbacks so far */

/* SDL's thread: `len` bytes of 16-bit stereo, from the ring. */
static void play(void *unused, Uint8 *out, int len)
{
    (void)unused;
    int16_t *o = (int16_t *)out;
    uint32_t want = (uint32_t)len / 4;
    uint64_t w = __atomic_load_n(&ring->write_pos, __ATOMIC_ACQUIRE);
    uint64_t avail = w - taken;
    if (avail > frames)
        avail = 0;
    uint32_t n = want < avail ? want : (uint32_t)avail;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = (uint32_t)((taken + i) & (frames - 1)) * 2;
        o[2 * i] = ring->data[at];
        o[2 * i + 1] = ring->data[at + 1];
    }
    memset(o + 2 * n, 0, (size_t)(want - n) * 4);
    if (n < want && taken > 0)
        ring->xruns++;                  /* silence played: as a card would */
    taken += n;
    __atomic_store_n(&ring->read_pos, taken, __ATOMIC_RELEASE);
    SDL_AtomicAdd(&periods, 1);
}

/* No sound on the PC: take what a card would have played by now. */
static void by_clock(int64_t start, uint64_t *skipped)
{
    uint64_t due = (uint64_t)(sys_clock() - start) / 1000 * RATE / 1000000 - *skipped;
    uint64_t want = due - taken;
    uint64_t w = __atomic_load_n(&ring->write_pos, __ATOMIC_ACQUIRE);
    uint64_t avail = w - taken;
    if (avail > frames)
        avail = 0;
    if (want > avail) {
        if (taken > 0)
            ring->xruns++;
        *skipped += want - avail;
        want = avail;
    }
    taken += want;
    __atomic_store_n(&ring->read_pos, taken, __ATOMIC_RELEASE);
}

int main(void)
{
    if (sys_register("sound") < 0) {
        fprintf(stderr, "simsound: cannot register \"sound\"\n");
        return 1;
    }
    int64_t audiod = -1;
    for (int i = 0; i < 300 && audiod < 0; i++) {
        audiod = sys_lookup("audio");
        if (audiod < 0)
            sys_sleep(10);
    }
    if (audiod < 0) {
        fprintf(stderr, "simsound: no playback service\n");
        return 1;
    }

    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    memset(&rp, 0, sizeof rp);
    rq.op = AUDIO_ATTACH;
    rq.rate = RATE;
    snprintf(rq.name, sizeof rq.name, "sim");
    if (sys_call((uint64_t)audiod, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        fprintf(stderr, "simsound: audiod refused the device (%lld)\n", (long long)rp.status);
        return 1;
    }
    int64_t addr = sys_shm_map(rp.shm_id);
    if (addr < 0)
        return 1;
    ring = (struct audio_ring *)(uintptr_t)addr;
    frames = rp.frames;

    SDL_AudioDeviceID dev = 0;
    if (SDL_Init(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want = { .freq = RATE, .format = AUDIO_S16SYS, .channels = 2,
                               .samples = 512, .callback = play }, got;
        dev = SDL_OpenAudioDevice(NULL, 0, &want, &got, 0);   /* SDL converts if it must */
    }
    if (dev) {
        printf("simsound: the PC's sound (%s), %d Hz\n", SDL_GetCurrentAudioDriver(), RATE);
        SDL_PauseAudioDevice(dev, 0);
    } else {
        printf("simsound: no sound on the PC (%s): keeping time only\n", SDL_GetError());
    }
    fflush(stdout);

    int64_t start = sys_clock();
    uint64_t skipped = 0;
    int seen = 0;
    for (;;) {
        struct rat_message m;
        int64_t from = sys_receive_timeout(&m, PERIOD_MS);
        if (from >= 0 && (uint64_t)from == (uint64_t)audiod && m.type == AUDIO_MSG_DETACH)
            break;
        if (dev) {
            int now = SDL_AtomicGet(&periods);
            if (now == seen)
                continue;
            seen = now;
        } else {
            by_clock(start, &skipped);
        }
        memset(&m, 0, sizeof m);
        m.type = AUDIO_MSG_CONSUMED;
        sys_send((uint64_t)audiod, &m);
    }
    if (dev)
        SDL_CloseAudioDevice(dev);
    SDL_Quit();
    return 0;
}
