/*
 * mic.c - the microphone's samples, from the driver's ring into the graph.
 *
 * The graph runs when the card wants more to play, the driver delivers when
 * its recorder has filled a buffer. Both go by the same clock, but not at the
 * same moment, and both come in lumps, which differ from card to card. So some
 * sound waits here in between, and how much is learned: needed().
 */
#include "mic.h"
#include "audiograph.h"
#include "nodes.h"
#include "rat.h"

#define FULL 32768.0f
#define LOOKS 10                /* deliveries to watch before the sound starts */
#define START_BLOCKS 96         /* the recorder may take so long to start (half a second) */

static struct {
    struct audio_ring *ring;
    uint32_t frames;            /* our own copy: never the ring's */
    uint64_t rd;                /* frames taken */
    int      listening;
    int      flowing;           /* enough has come: sound goes on */
    uint32_t waited;            /* blocks since it last flowed */
    uint32_t level;             /* frames that waited when it began to flow */
    /* Learned; kept until the driver goes. */
    uint64_t seen;              /* the driver's position at the last look */
    uint32_t looks;             /* deliveries seen, up to LOOKS */
    uint32_t lump;              /* the most it delivered at once */
    uint32_t taking, taken;     /* the graph's frames since the last delivery; the most */
    uint32_t more;              /* added because that was not enough */
} mic;

void mic_open(struct audio_ring *ring, uint32_t frames)
{
    memset(&mic, 0, sizeof mic);
    mic.ring = ring;
    mic.frames = frames;
}

void mic_close(void)
{
    mic.ring = 0;
    mic.listening = 0;
}

static uint64_t written(void)
{
    return __atomic_load_n(&mic.ring->write_pos, __ATOMIC_ACQUIRE);
}

static uint32_t reason(uint64_t frames)
{
    return frames > mic.frames / 5 ? mic.frames / 5 : (uint32_t)frames;
}

/* The driver's lump, as it says; within reason. */
static uint32_t period(void)
{
    uint32_t p = __atomic_load_n(&mic.ring->period, __ATOMIC_RELAXED);
    return p < AUDIO_BLOCK ? AUDIO_BLOCK : reason(p);
}

/* A delivery may just have been missed, and the graph may take its most before
   the next. And two blocks more: a gap in a recording is worse than 10 ms. */
static uint32_t needed(void)
{
    uint32_t p = period(), lump = mic.lump > p ? mic.lump : p, taken = mic.taken > p ? mic.taken : p;
    uint32_t n = lump + taken + 2 * AUDIO_BLOCK + mic.more;
    return n > mic.frames / 2 ? mic.frames / 2 : n;
}

/* The graph takes a block, and the driver is at `w`. */
static void learn(uint64_t w, uint32_t frames)
{
    if (w != mic.seen) {
        uint32_t lump = reason(w - mic.seen);
        if (lump > mic.lump)
            mic.lump = lump;
        mic.seen = w;
        mic.taking = 0;
        if (mic.looks < LOOKS)
            mic.looks++;
    }
    mic.taking = reason((uint64_t)mic.taking + frames);
    if (mic.looks && mic.taking > mic.taken)    /* (not while the recorder starts) */
        mic.taken = mic.taking;
}

uint32_t mic_delay(void)
{
    return !mic.ring ? 0 : mic.flowing ? mic.level : needed();
}

void mic_listen(int on)
{
    if (mic.ring && on) {
        mic.rd = mic.seen = written();  /* nothing from before */
        mic.looks = mic.taking = 0;
    }
    mic.listening = mic.ring && on;
    mic.flowing = 0;
    mic.waited = 0;
}

void mic_run(void *context, const float *in, float *out, uint32_t frames)
{
    (void)context;
    (void)in;
    memset(out, 0, 2 * AG_BLOCK_MAX * sizeof *out);
    if (!mic.listening)
        return;

    uint64_t w = written();
    learn(w, frames);
    uint64_t waiting = w - mic.rd;
    uint32_t level = needed();
    if (waiting > level + 2 * AUDIO_BLOCK + (mic.lump > period() ? mic.lump : period())) {
        mic.rd = w >= level ? w - level : w;    /* we stood still, or the driver talks nonsense */
        waiting = w - mic.rd;
        if (mic.flowing)
            nodes_mic_late(1);
    }
    if (!mic.flowing) {
        if (waiting < level || mic.looks < LOOKS) {
            if (++mic.waited > START_BLOCKS)
                nodes_mic_late(1);
            return;
        }
        mic.flowing = 1;
        mic.level = level;
        mic.waited = 0;
    }
    if (waiting < frames) {                     /* the driver fell behind: gather again */
        mic.flowing = 0;
        if (needed() < mic.frames / 2)
            mic.more += AUDIO_BLOCK;
        nodes_mic_late(1);
        return;
    }
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t slot = (uint32_t)((mic.rd + i) & (mic.frames - 1)) * 2;
        for (int c = 0; c < 2; c++)
            out[c * AG_BLOCK_MAX + i] = (float)mic.ring->data[slot + c] / FULL;
    }
    nodes_mic_late(0);
    mic.rd += frames;
    __atomic_store_n(&mic.ring->read_pos, mic.rd, __ATOMIC_RELEASE);
}
