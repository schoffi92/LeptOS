#pragma once
#include <stdint.h>

/*
 * The audio graph: nodes with input and output ports, and links between
 * them. A sound card, a program, an effect and a third-party software card
 * are all nodes. audiod runs the graph once per block of sound.
 *
 * Every port carries one channel of float samples, -1.0 to 1.0. An output
 * may feed many inputs (each gets the same samples); the outputs linked to
 * one input are added up. An input without a link hears silence.
 *
 * Links may not form a loop. A software card that is used before and after
 * another program is two nodes, one per direction.
 *
 * This file knows nothing about audiod or LeptOS: tools/audiograph-check
 * tests it on the build machine (make audiograph-check).
 */

#define AG_NODES_MAX 16
#define AG_PORTS_MAX 32         /* of a node, in each direction */
#define AG_LINKS_MAX 128
#define AG_BLOCK_MAX 256        /* frames in one block */
#define AG_NAME_MAX  32

/* What the calls return when they do not do it. */
#define AG_EINVAL -1            /* no such node or port; too many frames */
#define AG_EFULL  -2            /* no room for another node or link */
#define AG_EEXIST -3            /* that link is there already */
#define AG_ELOOP  -4            /* the link would close a loop */

/* A node's work for one block: read its inputs, write its outputs. Port p's
   samples are in[p * AG_BLOCK_MAX] and on; the same for out. */
typedef void (*ag_process)(void *context, const float *in, float *out, uint32_t frames);

struct ag_node {
    uint8_t used;
    uint8_t ins, outs;          /* how many ports */
    char name[AG_NAME_MAX];
    float *in, *out;            /* ins (outs) * AG_BLOCK_MAX samples each */
    ag_process process;         /* or NULL: somebody else fills `out` */
    void *context;
};

struct ag_link {
    uint8_t used;
    uint8_t from, out;          /* node `from`, its output port `out` ... */
    uint8_t to, in;             /* ... to node `to`, its input port `in` */
};

struct audiograph {
    struct ag_node nodes[AG_NODES_MAX];
    struct ag_link links[AG_LINKS_MAX];
    uint8_t order[AG_NODES_MAX];    /* the nodes, in the order they run */
    uint32_t order_count;
};

void ag_init(struct audiograph *g);

/* A new node -> its number. The buffers stay the caller's. */
int ag_add(struct audiograph *g, const char *name, uint32_t ins, uint32_t outs,
           float *in, float *out, ag_process process, void *context);

/* A node goes, and its links with it. */
int ag_remove(struct audiograph *g, int node);

int ag_link(struct audiograph *g, int from, uint32_t out, int to, uint32_t in);
int ag_unlink(struct audiograph *g, int from, uint32_t out, int to, uint32_t in);

/* One block: every node once, each after all the nodes it hears. */
int ag_run(struct audiograph *g, uint32_t frames);
