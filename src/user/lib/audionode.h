#pragma once
#include <stdint.h>
#include <rat/abi.h>
#include <rat/audio.h>

/*
 * A node of our own in audiod's graph (rat/audio.h, "The graph"), and the
 * graph's links. A program adds its nodes, then receives messages:
 *
 *   while (sys_receive(&m) >= 0)
 *       if (audio_node_message(&n, &m)) {
 *           ... audio_node_in(&n, port) -> audio_node_out(&n, port),
 *               n.mem->frames samples each ...
 *           audio_node_done(&n);
 *       }
 *
 * All calls return 0 or a negative RAT_E* code: RAT_EPERM, not in the group
 * audio (or somebody else's node); RAT_EFULL, too many nodes or links.
 */

struct audio_node {
    int64_t  server;                    /* audiod's pid */
    uint32_t id;
    uint32_t ins, outs;
    uint64_t seen;                      /* the last block we were given */
    int64_t began;                      /* ... and when */
    struct audio_node_memory *mem;
};

/* delay: frames the program itself holds the sound back (an effect that looks
   ahead); the block the graph adds is not in it. */
int audio_node_add(struct audio_node *n, const char *name, uint32_t ins, uint32_t outs, uint32_t delay);
int audio_node_remove(struct audio_node *n);

/* The other way, without messages, for a thread that does nothing else: a
   node added with audio_node_add_calls, then only audio_node_wait. It says
   that the last block is done and waits for the next: 0, or RAT_ENOENT (the
   node was removed), or another code (audiod ended). */
int audio_node_add_calls(struct audio_node *n, const char *name, uint32_t ins, uint32_t outs, uint32_t delay);
int audio_node_wait(struct audio_node *n);
/* A process of the same user that the thread waits for in every block is as
   urgent as the thread, until the node goes: 0, or RAT_ENOPROC, _EPERM, _EFULL. */
int audio_node_helper(struct audio_node *n, uint64_t pid);

/* 1: there is a new block for n. 0: the message was about something else, or
   the block was done already. */
int audio_node_message(struct audio_node *n, const struct rat_message *m);
void audio_node_done(struct audio_node *n);

static inline float *audio_node_in(struct audio_node *n, uint32_t port)
{
    return n->mem->data + port * AUDIO_BLOCK;
}

static inline float *audio_node_out(struct audio_node *n, uint32_t port)
{
    return n->mem->data + (n->ins + port) * AUDIO_BLOCK;
}

/* Links, by the nodes' numbers. RAT_ENOENT: no such node; RAT_ELOOP: it would
   close a loop; RAT_EEXIST: it is there. */
int audio_link(uint32_t from, uint32_t out, uint32_t to, uint32_t in);
int audio_unlink(uint32_t from, uint32_t out, uint32_t to, uint32_t in);

/* All nodes and links. (It is big: keep it static.) */
int audio_get_graph(struct audio_graph *g);

/* How long the nodes work, and what was late. (Big, too.) */
int audio_get_top(struct audio_top *t);

/* The shared transport: a command (rat/audio.h), and how it is then; `out`
   may be NULL. */
int audio_transport(uint32_t command, uint64_t value, struct audio_transport *out);
