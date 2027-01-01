/*
 * waiters.c - calls that wait (netd.h): several threads of a program may
 * accept or receive on one socket; the first that came is served first.
 */
#include "netd.h"
#include "rat.h"

int waiter_add(struct waiters *q, int64_t client, uint32_t size, uint32_t timeout_ms)
{
    if (q->n == WAITERS_MAX) return 0;
    struct waiter *w = &q->w[q->n++];
    w->client = client;
    w->size = size;
    w->deadline = timeout_ms ? now_ms() + timeout_ms : 0;
    if (w->deadline) want_timer(w->deadline);
    return 1;
}

static struct waiter take(struct waiters *q, uint32_t i)
{
    struct waiter w = q->w[i];
    for (q->n--; i < q->n; i++)         /* the order stays */
        q->w[i] = q->w[i + 1];
    return w;
}

struct waiter waiter_next(struct waiters *q) { return take(q, 0); }

int64_t waiter_late(struct waiters *q, uint64_t now)
{
    for (uint32_t i = 0; i < q->n; i++) {
        if (!q->w[i].deadline) continue;
        if (now >= q->w[i].deadline) return take(q, i).client;
        want_timer(q->w[i].deadline);
    }
    return -1;
}

int waiter_drop(struct waiters *q, int64_t client, uint32_t *size)
{
    for (uint32_t i = 0; i < q->n; i++)
        if (q->w[i].client == client) {
            struct waiter w = take(q, i);
            if (size) *size = w.size;
            return 1;
        }
    return 0;
}
