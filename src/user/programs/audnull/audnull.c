/*
 * audnull - the null sound driver.
 *
 * Behaves like a sound card that plays at 48000 Hz into nowhere: every
 * period (10 ms) it takes from the device ring as many frames as real time
 * says a card would have played, and tells audiod (AUDIO_MSG_CONSUMED),
 * exactly as a hardware driver does after each DMA interrupt. That keeps
 * audiod, and every program waiting on it, running at the right pace on a
 * machine with no sound card, and lets the whole pipeline be tested
 * without one.
 *
 * A real card goes first: audiod refuses audnull while there is one, and one
 * that comes displaces it (AUDIO_MSG_DETACH). audnull then waits, and plays
 * when that card is unplugged or its driver ends (AUDIO_MSG_ATTACH): so
 * programs that play never wait for a card that is not there. If audiod is
 * restarted, audnull attaches to the new one.
 */

#include <rat/audio.h>
#include "rat.h"

#define RATE      48000
#define PERIOD_MS 10

/* Attach to audiod and play until it ends: 1. Or until we cannot go on: 0. */
static int play(int64_t audiod);

/* Another card is in use: wait until it has gone: 1. Audiod ended: 0. */
static int wait_for_turn(int64_t audiod)
{
    for (;;) {
        struct rat_message m;
        int64_t from = sys_receive(&m);
        if (from == audiod && m.type == AUDIO_MSG_ATTACH)
            return 1;
        if (from == RAT_KERNEL_PID && m.type == RAT_MSG_EXITED) {
            uint64_t pid;
            memcpy(&pid, m.data, sizeof pid);
            if (pid == (uint64_t)audiod)
                return 0;
        }
    }
}

int main(void)
{
    sys_procctl(RAT_PROC_SETRT, 0, AUDIO_RT_DRIVER);    /* like a real driver (lib/snddrv.c) */
    int64_t audiod = -1;
    for (int i = 0; i < 300 && audiod < 0; i++) {   /* audiod may start after us */
        audiod = sys_lookup("audio");
        if (audiod < 0)
            sys_sleep(10);
    }
    if (audiod < 0) {
        print("audnull: no playback service\n");
        return 1;
    }
    while (play(audiod))
        do
            sys_sleep(50);
        while ((audiod = sys_lookup("audio")) < 0);
    return 0;
}

static int play(int64_t audiod)
{
    sys_watch((uint64_t)audiod);        /* first: it may end any moment */
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_ATTACH;
    rq.rate = RATE;
    rq.name[0] = 'n'; rq.name[1] = 'u'; rq.name[2] = 'l'; rq.name[3] = 'l';
again:
    memset(&rp, 0, sizeof rp);
    if (sys_call((uint64_t)audiod, &rq, sizeof rq, &rp, sizeof rp) < 0)
        return 1;                       /* it ended just now */
    if (rp.status == RAT_EEXIST) {
        if (!wait_for_turn(audiod))
            return 1;
        goto again;
    }
    if (rp.status < 0) {
        print("audnull: could not attach\n");
        return 0;
    }
    int64_t addr = sys_shm_map(rp.shm_id);
    if (addr < 0) {
        print("audnull: cannot map the ring\n");
        return 0;
    }
    struct audio_ring *ring = (struct audio_ring *)addr;
    uint32_t frames = rp.frames;           /* audiod's answer, not the ring header */

    int64_t start = sys_clock();
    uint64_t taken = 0;                    /* = our read_pos */
    uint64_t skipped = 0;                  /* frames of time lost to an empty ring */
    for (;;) {
        /* Wait one period. A message cuts the wait short: audiod telling us
           to make way for a real card, or the kernel that audiod ended. */
        struct rat_message m;
        int64_t from = sys_receive_timeout(&m, PERIOD_MS);
        if (from >= 0 && (uint64_t)from == (uint64_t)audiod && m.type == AUDIO_MSG_DETACH) {
            print("audnull: replaced by a sound card driver\n");
            sys_shm_unmap((uint64_t)addr);
            if (!wait_for_turn(audiod))
                return 1;
            goto again;
        }

        if (from == RAT_KERNEL_PID && m.type == RAT_MSG_EXITED) {
            uint64_t pid;
            memcpy(&pid, m.data, sizeof pid);
            if (pid == (uint64_t)audiod) {
                sys_shm_unmap((uint64_t)addr);
                return 1;
            }
        }

        /* How many frames a card would have played by now. */
        uint64_t due = (uint64_t)(sys_clock() - start) / 1000 * RATE / 1000000 - skipped;
        uint64_t want = due - taken;
        uint64_t w = __atomic_load_n(&ring->write_pos, __ATOMIC_ACQUIRE);
        uint64_t avail = w - taken;
        if (avail > frames)
            avail = 0;
        if (want > avail) {
            /* The ring ran dry. (audiod mixes silence when nobody plays,
               so this only happens when it falls behind.) A real card
               would play silence meanwhile and not owe those frames
               later: skip that time. */
            if (taken > 0)
                ring->xruns++;
            skipped += want - avail;
            want = avail;
        }
        taken += want;
        __atomic_store_n(&ring->read_pos, taken, __ATOMIC_RELEASE);

        memset(&m, 0, sizeof m);
        m.type = AUDIO_MSG_CONSUMED;
        sys_send((uint64_t)audiod, &m);
    }
}
