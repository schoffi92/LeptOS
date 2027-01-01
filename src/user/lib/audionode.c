/*
 * audionode.c - nodes and links of audiod's graph (see audionode.h).
 */
#include "audionode.h"
#include "rat.h"

static int64_t ask(struct audio_graph_request *rq, void *reply, size_t size)
{
    int64_t server = sys_lookup("audio");
    if (server < 0)
        return server;
    int64_t n = sys_call((uint64_t)server, rq, sizeof *rq, reply, size);
    if (n < 0)
        return n;
    int64_t status;
    if ((uint64_t)n < sizeof status)
        return RAT_EIO;
    memcpy(&status, reply, sizeof status);
    return status < 0 ? status : (uint64_t)n < size ? RAT_EIO : server;
}

static int add(struct audio_node *n, const char *name, uint32_t ins, uint32_t outs, uint32_t delay,
               uint32_t how)
{
    struct audio_graph_request rq = { .op = AUDIO_NODE_ADD, .ins = ins, .outs = outs, .delay = delay,
                                      .command = how };
    struct audio_reply rp;
    for (int i = 0; name[i] && i < AUDIO_NAME_MAX - 1; i++)
        rq.name[i] = name[i];
    memset(n, 0, sizeof *n);
    int64_t server = ask(&rq, &rp, sizeof rp);
    if (server < 0)
        return (int)server;
    n->server = server;
    n->id = rp.stream;
    n->ins = ins;
    n->outs = outs;
    int64_t at = sys_shm_map(rp.shm_id);
    if (at < 0) {
        audio_node_remove(n);
        return (int)at;
    }
    n->mem = (struct audio_node_memory *)at;
    return 0;
}

int audio_node_add(struct audio_node *n, const char *name, uint32_t ins, uint32_t outs, uint32_t delay)
{
    return add(n, name, ins, outs, delay, AUDIO_BY_MESSAGE);
}

int audio_node_add_calls(struct audio_node *n, const char *name, uint32_t ins, uint32_t outs, uint32_t delay)
{
    return add(n, name, ins, outs, delay, AUDIO_BY_CALL);
}

/* The block n->seen is done: say so, and how long it took. */
static void finished(struct audio_node *n)
{
    if (n->began)
        n->mem->took = (uint64_t)(sys_clock() - n->began);
    n->began = 0;
    __atomic_store_n(&n->mem->done, n->seen, __ATOMIC_RELEASE);
}

int audio_node_wait(struct audio_node *n)
{
    struct audio_graph_request rq = { .op = AUDIO_NODE_WAIT, .from = n->id, .value = n->seen };
    struct audio_reply rp;
    int64_t r;
    finished(n);
    do {
        r = sys_call((uint64_t)n->server, &rq, sizeof rq, &rp, sizeof rp);
        if (r >= 0)
            r = r < (int64_t)sizeof rp ? RAT_EIO : rp.status;
    } while (r == RAT_EINTR);
    if (r == 0) {
        n->seen = __atomic_load_n(&n->mem->block, __ATOMIC_ACQUIRE);
        n->began = sys_clock();
    }
    return (int)r;
}

int audio_node_remove(struct audio_node *n)
{
    struct audio_graph_request rq = { .op = AUDIO_NODE_REMOVE, .from = n->id };
    struct audio_reply rp;
    int64_t r = ask(&rq, &rp, sizeof rp);
    if (n->mem)
        sys_shm_unmap((uint64_t)n->mem);
    n->mem = 0;
    return r < 0 ? (int)r : 0;
}

int audio_node_message(struct audio_node *n, const struct rat_message *m)
{
    uint32_t id;
    memcpy(&id, m->data, sizeof id);
    if (!n->mem || m->type != AUDIO_MSG_BLOCK || (int64_t)m->sender != n->server || id != n->id)
        return 0;
    uint64_t block = __atomic_load_n(&n->mem->block, __ATOMIC_ACQUIRE);
    if (block == n->seen)
        return 0;               /* we were late, and did a newer one already */
    n->seen = block;
    n->began = sys_clock();
    return 1;
}

void audio_node_done(struct audio_node *n)
{
    struct rat_message m;
    memset(&m, 0, sizeof m);
    m.type = AUDIO_MSG_DONE;
    memcpy(m.data, &n->id, sizeof n->id);
    finished(n);
    sys_send((uint64_t)n->server, &m);
}

int audio_node_helper(struct audio_node *n, uint64_t pid)
{
    struct audio_graph_request rq = { .op = AUDIO_NODE_HELPER, .from = n->id, .value = pid };
    struct audio_reply rp;
    int64_t r = ask(&rq, &rp, sizeof rp);
    return r < 0 ? (int)r : 0;
}

static int link_call(uint32_t op, uint32_t from, uint32_t out, uint32_t to, uint32_t in)
{
    struct audio_graph_request rq = { .op = op, .from = from, .out = out, .to = to, .in = in };
    struct audio_reply rp;
    int64_t r = ask(&rq, &rp, sizeof rp);
    return r < 0 ? (int)r : 0;
}

int audio_link(uint32_t from, uint32_t out, uint32_t to, uint32_t in)
{
    return link_call(AUDIO_LINK, from, out, to, in);
}

int audio_unlink(uint32_t from, uint32_t out, uint32_t to, uint32_t in)
{
    return link_call(AUDIO_UNLINK, from, out, to, in);
}

int audio_get_graph(struct audio_graph *g)
{
    struct audio_graph_request rq = { .op = AUDIO_GRAPH };
    int64_t r = ask(&rq, g, sizeof *g);
    return r < 0 ? (int)r : 0;
}

int audio_get_top(struct audio_top *t)
{
    struct audio_graph_request rq = { .op = AUDIO_TOP };
    int64_t r = ask(&rq, t, sizeof *t);
    return r < 0 ? (int)r : 0;
}

int audio_transport(uint32_t command, uint64_t value, struct audio_transport *out)
{
    struct audio_graph_request rq = { .op = AUDIO_TRANSPORT, .command = command, .value = value };
    struct audio_transport_reply rp;
    int64_t r = ask(&rq, &rp, sizeof rp);
    if (r >= 0 && out)
        *out = rp.transport;
    return r < 0 ? (int)r : 0;
}
