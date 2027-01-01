#pragma once

#include <stdint.h>
#include <rat/abi.h>
#include <rat/audio.h>

/*
 * The part every sound card driver shares: its link to the playback service.
 * A driver does the hardware (DMA buffers, interrupts); this does the rest:
 *
 *   snd_init      register "sound" (so the null driver steps aside)
 *   snd_wait      wait for the next message; meanwhile look for audiod and
 *                 attach to it (the kernel starts drivers long before init
 *                 starts audiod), and again if audiod is restarted
 *   snd_fill      copy the next period from audiod's device ring into a DMA
 *                 buffer (silence for what is missing, or before attaching)
 *   snd_consumed  tell audiod a period was played, so it mixes more
 *
 * A driver with a main loop of its own (xhcid) has the parts of snd_wait:
 * snd_link_init instead of snd_init, snd_look now and then, snd_handle for each
 * message, snd_leave when the card is unplugged.
 *
 * A driver that can record sets `record` before the first snd_wait. It is
 * called from there with 1 when somebody wants to hear the microphone and
 * with 0 when nobody does any more; in between, snd_mic takes each period.
 */

struct snd_link {
    char     name[AUDIO_NAME_MAX];  /* how audiod will call us */
    uint32_t rate;
    int64_t  audiod;                /* -1 until found */
    struct audio_ring *ring;        /* 0 until attached (or after a detach) */
    uint32_t frames;                /* ring capacity, from audiod's reply */
    uint32_t want_frames;           /* the capacity to ask for (0: audiod's
                                       choice); set before attaching */
    uint64_t taken;                 /* = our read_pos */
    int      plugged;               /* the user plugged the card in: it goes first */
    int64_t  asked;                 /* when snd_wait_ms began to wait */
    int64_t  missed_from;           /* snd_missed: counting since, */
    uint32_t missed;                /* ... how many, */
    uint64_t played;                /* ... and the frames the card took */
    void   (*record)(int on);       /* start or stop recording; 0: no microphone */
    int      recording;
    struct audio_ring *mic;         /* the microphone's ring, or 0 */
    uint32_t mic_frames;
    uint64_t given;                 /* = our write_pos there */
};

void snd_init(struct snd_link *l, const char *name, uint32_t rate);

/* The same without the name "sound" and the urgency. */
void snd_link_init(struct snd_link *l, const char *name, uint32_t rate);
/* Look for audiod, if it is not found yet, and attach to it. */
void snd_look(struct snd_link *l);
/* A message from `from`: 1 if it was audiod's, or about audiod. */
int snd_handle(struct snd_link *l, int64_t from, const struct rat_message *m);
/* The card is gone: audiod is told, and plays on another. */
void snd_leave(struct snd_link *l);

/* Wait for a message (an IRQ, usually). Returns the sender's pid. Messages
   from audiod are handled here and never returned. */
int64_t snd_wait(struct snd_link *l, struct rat_message *m);

/* The same, but RAT_ETIMEOUT after timeout_ms without a message (0: wait
   for one). For a driver that checks its card itself until its first
   interrupt comes (ac97d, hdad). */
int64_t snd_wait_ms(struct snd_link *l, struct rat_message *m, uint64_t timeout_ms);

/* Fill `frames` stereo frames at dst. */
void snd_fill(struct snd_link *l, int16_t *dst, uint32_t frames);

/* No interrupt came for a while, but the card had finished something. 1: that
   happens often, and the card falls behind the clock, as it does when it waits
   for us, or laps us. Then the driver should use longer buffers. A virtual
   machine may hold interrupts back while its processor is busy (VirtualBox on
   Hyper-V does). A look that came late itself does not count: then we did not
   get to run. */
int snd_missed(struct snd_link *l);

void snd_consumed(struct snd_link *l);

/* `frames` stereo frames from the microphone. */
void snd_mic(struct snd_link *l, const int16_t *src, uint32_t frames);
