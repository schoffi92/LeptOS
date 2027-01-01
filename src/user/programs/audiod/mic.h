#pragma once
#include <rat/audio.h>

/*
 * The microphone's samples on their way from the driver into the graph
 * (rat/audio.h, "The microphone").
 */

/* The driver's ring (`frames` long) is there, or gone. */
void mic_open(struct audio_ring *ring, uint32_t frames);
void mic_close(void);

/* Somebody listens from now on, or nobody does. */
void mic_listen(int on);

/* How many frames the sound waits here. */
uint32_t mic_delay(void);

/* The node "Microphone": two outputs. */
void mic_run(void *context, const float *in, float *out, uint32_t frames);
