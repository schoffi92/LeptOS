#pragma once
#include <stdint.h>

/*
 * Speaker protection: the last thing the sound goes through before the
 * card, so that no program can feed a speaker what may break it.
 *
 *   1. Faults: NaN, infinity and absurdly large samples become silence.
 *      This is done always, with the protection off too.
 *   2. Filter: what is below 20 Hz goes, a constant level above all. Nobody
 *      hears it, but it pushes the cone out and heats the coil.
 *   3. Peak limiter: no sample leaves above SPEAKER_CEILING. A louder
 *      moment is turned down as a whole, not cut off: cutting makes harsh
 *      overtones, which go to the tweeter.
 *   4. Loudness: sound that stays louder than SPEAKER_LOUD for seconds (a
 *      test tone, noise at full volume) is turned down to it. Music is
 *      not as loud as that for long.
 *   5. Fade-in: a tenth of a second when the card comes, against a thump.
 *
 * It knows the samples only, not the speaker: it cannot promise that every
 * speaker survives. This file knows nothing about audiod or LeptOS:
 * tools/speaker-check tests it on the build machine (make speaker-check).
 */

#define SPEAKER_CEILING 0.89f   /* the highest sample let out: -1 dB */
#define SPEAKER_LOUD    0.5f    /* allowed for long: RMS, -6 dB */

struct speaker {
    int on;
    uint32_t rate;
    double b0, b1, b2, a1, a2;  /* the filter's numbers ... */
    double z[2][2];             /* ... and its memory, left and right */
    float peak_gain, release;   /* the limiter: its gain now; how fast it recovers */
    float loud_gain;            /* the loudness stage's gain now */
    double power, sum[2];       /* the sound's mean square of the last seconds; being added up */
    uint32_t summed;            /* samples in sum[] */
    float fade;                 /* 0 to 1 */
};

/* For a card at `rate`: protection on, silent at first (the fade-in). */
void speaker_init(struct speaker *s, uint32_t rate);

/* On or off, while it plays. */
void speaker_switch(struct speaker *s, int on);

/* One block, in place. */
void speaker_run(struct speaker *s, float *left, float *right, uint32_t frames);
