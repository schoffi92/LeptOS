#pragma once
#include <rat/audio.h>
#include "audiograph.h"

/*
 * audiod's graph with everything in it: "Programs", the card, and the nodes
 * other programs add (rat/audio.h, "The graph").
 */

/* The graph with "Programs" in it: two outputs, filled by `run`. */
void nodes_init(ag_process run, float *out);

/* The card's node, two inputs, and two outputs that give the same again for
   whoever wants to listen: when its driver comes and goes. The first time
   "Programs" is linked to it; later the links the last card had. */
int nodes_card_add(const char *name, float *in, float *out, ag_process run, uint32_t rate);
void nodes_card_remove(void);

/* The microphone's node, two outputs: the same way. */
int nodes_mic_add(float *out, ag_process run);
void nodes_mic_remove(void);

/* Does a link lead from it? */
int nodes_mic_heard(void);

/* It had nothing to give for a block, or (0) it had. */
void nodes_mic_late(int late);

/* A node is still at work on the last block (and usually is in time). */
int nodes_busy(void);

/* One block of AUDIO_BLOCK frames; its first is heard at `heard`. */
void nodes_run(int64_t heard);

/* The card had nothing to play: for AUDIO_TOP's list. */
void nodes_dropout(void);

/* What AUDIO_TOP tells; the caller fills in what it knows itself (ahead,
   dropouts). */
void nodes_top(struct audio_top *t);

/* Program `pid` ended: its nodes go. */
void nodes_ended(uint64_t pid);

/* A call that is about the graph, of thread `tid`: answered here, at once or
   (AUDIO_NODE_WAIT) later. 1: a node finished its block. */
int nodes_call(uint64_t client, uint64_t tid, uint32_t uid, const struct audio_graph_request *rq);

/* A signal for thread `tid`, which may be waiting here (RAT_MSG_CANCEL). */
void nodes_cancel(uint64_t tid);
