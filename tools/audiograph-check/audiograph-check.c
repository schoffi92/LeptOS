/*
 * audiograph-check: the audio graph (src/user/lib/audiograph.c) on the build
 * machine: the order of the nodes, loops, links, and the samples themselves.
 *
 *   make audiograph-check     (prints each check; exits 1 if any fails)
 */

#include <stdio.h>
#include <string.h>

#include "../../src/user/lib/audiograph.c"

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    failures += !ok;
    printf("audiograph-check: %s %s\n", ok ? "PASS" : "FAIL", what);
}

#define FRAMES 64
static struct audiograph g;
static float ins[AG_NODES_MAX][4 * AG_BLOCK_MAX], outs[AG_NODES_MAX][4 * AG_BLOCK_MAX];

/* Sources: port p gives (p + 1) * (frame + 1) / 1024. */
static void ramp(void *context, const float *in, float *out, uint32_t frames)
{
    (void)in;
    for (int p = 0; p < *(int *)context; p++)
        for (uint32_t i = 0; i < frames; i++)
            out[p * AG_BLOCK_MAX + i] = (float)((p + 1) * (int)(i + 1)) / 1024;
}

/* An effect: the first input times a number. */
static void times(void *context, const float *in, float *out, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++)
        out[i] = in[i] * *(float *)context;
}

/* The user's software card: input 0 raw on output 0, times 0.5 on output 1. */
static void card(void *context, const float *in, float *out, uint32_t frames)
{
    (void)context;
    for (uint32_t i = 0; i < frames; i++) {
        out[i] = in[i];
        out[AG_BLOCK_MAX + i] = in[i] * 0.5f;
    }
}

static int one = 1, two = 2;
static float half = 0.5f, twice = 2, four = 4;

static int add(const char *name, int in, int out, ag_process f, void *context)
{
    int n = 0;
    while (n < AG_NODES_MAX && g.nodes[n].used)
        n++;
    return n < AG_NODES_MAX ? ag_add(&g, name, (uint32_t)in, (uint32_t)out, ins[n], outs[n], f, context)
                            : ag_add(&g, name, 0, 0, NULL, NULL, f, context);
}

/* Input `port` of node n is factor * (frame + 1) / 1024. */
static int hears(int n, int port, float factor)
{
    for (int i = 0; i < FRAMES; i++)
        if (ins[n][port * AG_BLOCK_MAX + i] != factor * (float)(i + 1) / 1024)
            return 0;
    return 1;
}

/* Every used node once, and every link from an earlier to a later one. */
static int order_ok(void)
{
    int at[AG_NODES_MAX], used = 0;
    memset(at, -1, sizeof at);
    for (uint32_t i = 0; i < g.order_count; i++) {
        if (g.order[i] >= AG_NODES_MAX || at[g.order[i]] != -1 || !g.nodes[g.order[i]].used)
            return 0;
        at[g.order[i]] = (int)i;
    }
    for (int n = 0; n < AG_NODES_MAX; n++)
        used += g.nodes[n].used;
    for (int l = 0; l < AG_LINKS_MAX; l++)
        if (g.links[l].used && at[g.links[l].from] >= at[g.links[l].to])
            return 0;
    return used == (int)g.order_count;
}

int main(void)
{
    /* Nodes alone. */
    ag_init(&g);
    check(ag_run(&g, FRAMES) == 0, "an empty graph runs");
    int speaker = add("speaker", 2, 0, NULL, NULL);
    int effect = add("effect", 1, 1, times, &half);
    int source = add("source", 0, 2, ramp, &two);
    check(speaker == 0 && effect == 1 && source == 2 && order_ok(), "three nodes without links: each once");
    ag_run(&g, FRAMES);
    check(hears(speaker, 0, 0), "an input without a link hears silence");

    /* A chain whose nodes were made back to front. */
    check(ag_link(&g, effect, 0, speaker, 0) == 0 && ag_link(&g, source, 0, effect, 0) == 0 && order_ok(),
          "a chain made back to front: source, effect, speaker");
    ag_run(&g, FRAMES);
    check(hears(speaker, 0, 0.5f), "... and its samples, in the same block");

    /* One output to two inputs; two outputs into one input. */
    check(ag_link(&g, source, 0, speaker, 1) == 0, "one output feeds two inputs");
    ag_run(&g, FRAMES);
    check(hears(speaker, 0, 0.5f) && hears(speaker, 1, 1), "... one raw, one with the effect");
    check(ag_link(&g, source, 1, speaker, 1) == 0, "two outputs into one input");
    ag_run(&g, FRAMES);
    check(hears(speaker, 1, 3), "... are added up");

    /* What is refused. */
    check(ag_link(&g, source, 0, effect, 0) == AG_EEXIST, "the same link again is refused");
    check(ag_link(&g, source, 2, effect, 0) == AG_EINVAL && ag_link(&g, source, 0, 9, 0) == AG_EINVAL &&
          ag_link(&g, -1, 0, effect, 0) == AG_EINVAL, "ports and nodes that are not there are refused");
    check(ag_run(&g, 0) == AG_EINVAL && ag_run(&g, AG_BLOCK_MAX + 1) == AG_EINVAL, "a block too small or too big");
    check(ag_link(&g, effect, 0, effect, 0) == AG_ELOOP && order_ok(), "a node linked to itself: a loop");
    int b = add("b", 1, 1, times, &twice), c = add("c", 1, 1, times, &four);
    check(ag_link(&g, effect, 0, b, 0) == 0 && ag_link(&g, b, 0, c, 0) == 0 &&
          ag_link(&g, c, 0, effect, 0) == AG_ELOOP && order_ok(), "a loop over three nodes is refused");
    ag_run(&g, FRAMES);
    check(hears(c, 0, 1) && hears(speaker, 0, 0.5f), "... and the graph plays on as before");

    /* Links and nodes go. */
    check(ag_unlink(&g, effect, 0, b, 0) == 0 && ag_unlink(&g, effect, 0, b, 0) == AG_EINVAL &&
          ag_link(&g, c, 0, effect, 0) == 0 && order_ok(), "with a link gone, the other way round is no loop");
    check(ag_remove(&g, effect) == 0 && ag_remove(&g, effect) == AG_EINVAL && order_ok(), "a node goes, with its links");
    ag_run(&g, FRAMES);
    check(hears(speaker, 0, 0) && hears(speaker, 1, 3), "... and only what it fed falls silent");

    /* A software card in front of a DAW: one input, raw and with an effect. */
    ag_init(&g);
    int daw = add("daw", 2, 1, times, &twice), soft = add("software card", 1, 2, card, NULL);
    int mic = add("microphone", 0, 1, ramp, &one), out = add("speaker", 1, 0, NULL, NULL);
    int back = add("software card, out", 1, 1, times, &half);
    check(ag_link(&g, soft, 0, daw, 0) == 0 && ag_link(&g, soft, 1, daw, 1) == 0 && ag_link(&g, back, 0, out, 0) == 0 &&
          ag_link(&g, daw, 0, back, 0) == 0 && ag_link(&g, mic, 0, soft, 0) == 0 && order_ok(),
          "microphone, software card, DAW, the card's other half, speaker");
    ag_run(&g, FRAMES);
    check(hears(daw, 0, 1) && hears(daw, 1, 0.5f), "the DAW gets the input raw and with the effect");
    check(hears(out, 0, 1), "... and is heard in the same block");

    /* As big as it gets: a chain through every node, linked in a mixed order. */
    ag_init(&g);
    for (int n = 0; n < AG_NODES_MAX; n++)
        add("n", 1, 1, times, &twice);
    check(add("one more", 1, 1, times, &twice) == AG_EFULL, "one node more than there is room for");
    int ok = 1;
    for (int k = 0; k < AG_NODES_MAX - 1; k++) {
        int i = k * 7 % (AG_NODES_MAX - 1);                     /* link i: node 5i to node 5(i + 1) */
        ok = ok && ag_link(&g, i * 5 % AG_NODES_MAX, 0, (i + 1) * 5 % AG_NODES_MAX, 0) == 0;
    }
    check(ok && order_ok(), "a chain through all sixteen nodes");
    check(ag_link(&g, (AG_NODES_MAX - 1) * 5 % AG_NODES_MAX, 0, 0, 0) == AG_ELOOP && order_ok(),
          "... whose end may not lead to its start");

    printf("audiograph-check: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
