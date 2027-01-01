/*
 * lsound.c - libsound (lsound.h): a thread for each node, which does nothing
 * but wait for a block (lib/audionode.c's audio_node_wait) and call the
 * program's function. The program's mailbox and signals stay its own: audiod
 * sends no messages, and the thread takes no signals.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include "audionode.h"
#include "rat.h"
#include "lsound.h"

#define STACK (256 * 1024)              /* the program's function runs on it */

struct lsound {
    struct audio_node node;
    lsound_process process;
    void *ud;
    pthread_t thread;
    int lost;
    const float *in[AUDIO_PORTS_MAX];
    float *out[AUDIO_PORTS_MAX];
};

static int fail(int64_t r)
{
    if (r >= 0)
        return 0;
    errno = r == RAT_EPERM ? EPERM : r == RAT_ENOENT ? ENOENT : r == RAT_EEXIST ? EEXIST
          : r == RAT_ENOPROC ? ESRCH : r == RAT_ELOOP ? ELOOP : r == RAT_EFULL ? ENOSPC : r == RAT_EINVAL ? EINVAL : EIO;
    return -1;
}

static void *work(void *arg)
{
    lsound *l = arg;
    int r;
    while ((r = audio_node_wait(&l->node)) == 0) {
        const struct audio_node_memory *m = l->node.mem;
        struct lsound_block b = {
            .frames = m->frames, .rate = m->rate, .frame = m->frame, .time = m->time,
            .transport = m->transport, .in = l->in, .out = l->out,
        };
        l->process(&b, l->ud);
    }
    if (r != RAT_ENOENT)                /* that is lsound_close's doing */
        __atomic_store_n(&l->lost, 1, __ATOMIC_RELEASE);
    return NULL;
}

lsound *lsound_open(const char *name, unsigned ins, unsigned outs, unsigned delay,
                    lsound_process process, void *ud)
{
    if (!name || !process || strlen(name) >= AUDIO_NAME_MAX) {
        errno = EINVAL;
        return NULL;
    }
    lsound *l = calloc(1, sizeof *l);
    if (!l)
        return NULL;
    l->process = process;
    l->ud = ud;
    if (fail(audio_node_add_calls(&l->node, name, ins, outs, delay)) < 0) {
        int e = errno;
        free(l);
        errno = e;
        return NULL;
    }
    for (unsigned p = 0; p < ins; p++)
        l->in[p] = audio_node_in(&l->node, p);
    for (unsigned p = 0; p < outs; p++)
        l->out[p] = audio_node_out(&l->node, p);

    pthread_attr_t a;
    sigset_t all, before;
    sigfillset(&all);
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, STACK);
    pthread_sigmask(SIG_SETMASK, &all, &before);        /* the thread starts with these */
    int e = pthread_create(&l->thread, &a, work, l);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    pthread_attr_destroy(&a);
    if (e) {
        audio_node_remove(&l->node);
        free(l);
        errno = e;
        return NULL;
    }
    return l;
}

void lsound_close(lsound *l)
{
    if (!l)
        return;
    /* Remove the node first: that ends the thread's wait. Its memory only
       after the thread, which may be at work in it. */
    struct audio_node n = l->node;
    n.mem = NULL;
    if (!lsound_lost(l))
        audio_node_remove(&n);
    pthread_join(l->thread, NULL);
    sys_shm_unmap((uint64_t)l->node.mem);
    free(l);
}

uint32_t lsound_id(const lsound *l)
{
    return l->node.id;
}

int lsound_helper(lsound *l, int pid)
{
    return fail(pid > 0 ? audio_node_helper(&l->node, (uint64_t)pid) : RAT_EINVAL);
}

int lsound_lost(const lsound *l)
{
    return __atomic_load_n(&l->lost, __ATOMIC_ACQUIRE);
}

int lsound_top(struct audio_top *t)
{
    return fail(audio_get_top(t));
}

int lsound_graph(struct audio_graph *g)
{
    return fail(audio_get_graph(g));
}

uint32_t lsound_find(const struct audio_graph *g, const char *name)
{
    for (uint32_t i = 0; i < g->nodes; i++)
        if (!strcmp(g->node[i].name, name))
            return g->node[i].id;
    return 0;
}

uint32_t lsound_card(const struct audio_graph *g)
{
    for (uint32_t i = 0; i < g->nodes; i++)
        if (g->node[i].uid == AUDIO_SYSTEM && g->node[i].ins)
            return g->node[i].id;
    return 0;
}

int lsound_link(uint32_t from, unsigned out, uint32_t to, unsigned in)
{
    return fail(audio_link(from, out, to, in));
}

int lsound_unlink(uint32_t from, unsigned out, uint32_t to, unsigned in)
{
    return fail(audio_unlink(from, out, to, in));
}

int lsound_transport(unsigned command, uint64_t value, struct audio_transport *now)
{
    return fail(audio_transport(command, value, now));
}
