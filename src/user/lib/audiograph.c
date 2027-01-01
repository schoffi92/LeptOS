/*
 * audiograph.c: the audio graph (audiograph.h).
 */

#include "audiograph.h"

void ag_init(struct audiograph *g)
{
    for (uint32_t i = 0; i < sizeof *g; i++)
        ((uint8_t *)g)[i] = 0;
}

static int is_node(const struct audiograph *g, int node)
{
    return node >= 0 && node < AG_NODES_MAX && g->nodes[node].used;
}

/* ---- The order ------------------------------------------------------------- */

/*
 * Write the numbers of all used nodes into order[], so that each node comes
 * after every node it hears: for every used link, link->from stands before
 * link->to. Returns how many nodes were written.
 *
 * If the links form a loop, the nodes in it (and those behind it) can never
 * have their turn: leave them out. The caller sees from the number that
 * some are missing.
 *
 *   used nodes: g->nodes[n].used, n from 0 to AG_NODES_MAX - 1
 *   used links: g->links[l].used, l from 0 to AG_LINKS_MAX - 1
 *
 * One way: a node is ready when no link leads to it from a node that is not
 * in order[] yet. Take a ready node, append it, and look again, until a look
 * over all nodes finds none.
 */
static uint32_t find_order(const struct audiograph *g, uint8_t order[AG_NODES_MAX])
{
    uint8_t done[AG_NODES_MAX] = { 0 };     /* in order[] already */
    uint32_t count = 0;
    int added;

    do {
        added = 0;
        for (int n = 0; n < AG_NODES_MAX; n++) {
            if (!g->nodes[n].used || done[n])
                continue;
            int waits = 0;                  /* for a node it hears */
            for (int l = 0; l < AG_LINKS_MAX && !waits; l++)
                waits = g->links[l].used && g->links[l].to == n && !done[g->links[l].from];
            if (waits)
                continue;
            order[count++] = (uint8_t)n;
            done[n] = 1;
            added = 1;
        }
    } while (added);
    return count;
}

/* The order anew after a change: 0, or AG_ELOOP (then the old one stays). */
static int reorder(struct audiograph *g)
{
    uint8_t order[AG_NODES_MAX];
    uint32_t nodes = 0, count = find_order(g, order);
    for (int n = 0; n < AG_NODES_MAX; n++)
        nodes += g->nodes[n].used;
    if (count != nodes)
        return AG_ELOOP;
    for (uint32_t i = 0; i < count; i++)
        g->order[i] = order[i];
    g->order_count = count;
    return 0;
}

/* ---- Nodes and links --------------------------------------------------------- */

int ag_add(struct audiograph *g, const char *name, uint32_t ins, uint32_t outs,
           float *in, float *out, ag_process process, void *context)
{
    if (ins > AG_PORTS_MAX || outs > AG_PORTS_MAX || (ins && !in) || (outs && !out))
        return AG_EINVAL;
    for (int n = 0; n < AG_NODES_MAX; n++) {
        struct ag_node *node = &g->nodes[n];
        if (node->used)
            continue;
        *node = (struct ag_node){ .used = 1, .ins = (uint8_t)ins, .outs = (uint8_t)outs,
                                  .in = in, .out = out, .process = process, .context = context };
        for (int i = 0; i < AG_NAME_MAX - 1 && name[i]; i++)
            node->name[i] = name[i];
        for (uint32_t i = 0; i < outs * AG_BLOCK_MAX; i++)
            out[i] = 0;
        reorder(g);
        return n;
    }
    return AG_EFULL;
}

int ag_remove(struct audiograph *g, int node)
{
    if (!is_node(g, node))
        return AG_EINVAL;
    for (int l = 0; l < AG_LINKS_MAX; l++)
        if (g->links[l].from == node || g->links[l].to == node)
            g->links[l].used = 0;
    g->nodes[node].used = 0;
    return reorder(g);
}

static struct ag_link *find_link(struct audiograph *g, int from, uint32_t out, int to, uint32_t in)
{
    for (int l = 0; l < AG_LINKS_MAX; l++) {
        struct ag_link *k = &g->links[l];
        if (k->used && k->from == from && k->out == out && k->to == to && k->in == in)
            return k;
    }
    return 0;
}

int ag_link(struct audiograph *g, int from, uint32_t out, int to, uint32_t in)
{
    if (!is_node(g, from) || !is_node(g, to) || out >= g->nodes[from].outs || in >= g->nodes[to].ins)
        return AG_EINVAL;
    if (find_link(g, from, out, to, in))
        return AG_EEXIST;
    for (int l = 0; l < AG_LINKS_MAX; l++) {
        struct ag_link *k = &g->links[l];
        if (k->used)
            continue;
        *k = (struct ag_link){ 1, (uint8_t)from, (uint8_t)out, (uint8_t)to, (uint8_t)in };
        int r = reorder(g);
        if (r)
            k->used = 0;
        return r;
    }
    return AG_EFULL;
}

int ag_unlink(struct audiograph *g, int from, uint32_t out, int to, uint32_t in)
{
    struct ag_link *k = find_link(g, from, out, to, in);
    if (!k)
        return AG_EINVAL;
    k->used = 0;
    return reorder(g);
}

/* ---- A block ------------------------------------------------------------------ */

int ag_run(struct audiograph *g, uint32_t frames)
{
    if (!frames || frames > AG_BLOCK_MAX)
        return AG_EINVAL;
    for (uint32_t o = 0; o < g->order_count; o++) {
        struct ag_node *node = &g->nodes[g->order[o]];
        for (uint32_t p = 0; p < node->ins; p++)
            for (uint32_t i = 0; i < frames; i++)
                node->in[p * AG_BLOCK_MAX + i] = 0;
        for (int l = 0; l < AG_LINKS_MAX; l++) {
            const struct ag_link *k = &g->links[l];
            if (!k->used || k->to != g->order[o])
                continue;
            const float *from = g->nodes[k->from].out + k->out * AG_BLOCK_MAX;
            float *to = node->in + k->in * AG_BLOCK_MAX;
            for (uint32_t i = 0; i < frames; i++)
                to[i] += from[i];
        }
        if (node->process)
            node->process(node->context, node->in, node->out, frames);
    }
    return 0;
}
