/* eventq.c - window events for programs that are slow to take them (eventq.h). */

#include "eventq.h"
#include <rat/window.h>
#include <string.h>

static int is_move(const struct rat_message *msg, struct win_mouse_event *m)
{
    if (msg->type != WIN_EVENT_MOUSE)
        return 0;
    memcpy(m, msg->data, sizeof *m);
    return m->kind == WIN_MOUSE_MOVE;
}

static int16_t add16(int a, int b)
{
    int s = a + b;
    return (int16_t)(s > INT16_MAX ? INT16_MAX : s < INT16_MIN ? INT16_MIN : s);
}

/* A movement right after another of the same window: one movement, to where
   the second ended, as far as both. */
static int join(struct rat_message *last, const struct rat_message *msg)
{
    struct win_mouse_event a, b;
    if (!is_move(last, &a) || !is_move(msg, &b) || a.window != b.window ||
        a.buttons != b.buttons || a.captured != b.captured)
        return 0;
    b.dx = add16(a.dx, b.dx);
    b.dy = add16(a.dy, b.dy);
    memcpy(last->data, &b, sizeof b);
    return 1;
}

static void take_out(struct eventq *q, int i)
{
    q->n--;
    for (; i < q->n; i++)                   /* (no memmove without the C library) */
        q->e[i] = q->e[i + 1];
}

void eventq_send(struct eventq *q, uint64_t to, const struct rat_message *msg)
{
    int last = -1, waiting = 0;
    for (int i = 0; i < q->n; i++)
        if (q->e[i].to == to) {
            last = i;
            waiting++;
        }
    if (last < 0) {
        struct rat_message m = *msg;
        if (q->send(to, &m) != RAT_EFULL)
            return;                         /* there, or nobody there */
    } else if (join(&q->e[last].msg, msg)) {
        return;
    }
    if (waiting >= EVENTQ_EACH || q->n == EVENTQ_MAX)
        return;                             /* it hangs: this one is lost */
    q->e[q->n].to = to;
    q->e[q->n++].msg = *msg;
}

int eventq_flush(struct eventq *q)
{
    uint64_t full[EVENTQ_MAX];              /* those with no room: the rest waits */
    int nfull = 0;
    for (int i = 0; i < q->n; ) {
        uint64_t to = q->e[i].to;
        int k = 0;
        while (k < nfull && full[k] != to)
            k++;
        if (k < nfull) {
            i++;
        } else if (q->send(to, &q->e[i].msg) == RAT_EFULL) {
            full[nfull++] = to;
            i++;
        } else {
            take_out(q, i);
        }
    }
    return q->n;
}

void eventq_forget(struct eventq *q, uint64_t to)
{
    for (int i = q->n - 1; i >= 0; i--)
        if (q->e[i].to == to)
            take_out(q, i);
}
