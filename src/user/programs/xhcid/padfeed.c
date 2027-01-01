/*
 * padfeed.c - xhcid's side of the pad service: a pad (pad.c, xbox.c) is
 * attached to inputd, its state fed on every change, and it is detached
 * when it goes (rat/pad.h).
 *
 * A pad is attached as soon as it is found, so that it is listed before
 * it is touched. inputd may not be up yet when a pad is found at boot, and
 * it may have started again since: a pad that is not attached is attached
 * at its next state or by padfeed_tick (once a second), and a feed that inputd does not know (RAT_ENOENT)
 * attaches again.
 */

#include "rat.h"
#include "padfeed.h"

static int64_t input = -1;

/* The pads not attached yet (padfeed_tick tries again). */
#define WAITING 16
static struct padfeed *waiting[WAITING];

static void wait_for_input(struct padfeed *f, int on)
{
    for (int i = 0; i < WAITING; i++)
        if (waiting[i] == f)
            waiting[i] = NULL;
    for (int i = 0; on && i < WAITING; i++)
        if (!waiting[i]) {
            waiting[i] = f;
            return;
        }
}

static int64_t call(const void *req, size_t len)
{
    if (input < 0)
        input = sys_lookup("input");
    if (input < 0)
        return RAT_ENOENT;
    struct pad_reply r;
    if (sys_call((uint64_t)input, req, len, &r, sizeof r) < (int64_t)sizeof r) {
        input = -1;                     /* look it up again next time */
        return RAT_ENOENT;
    }
    return r.status;
}

uint64_t padfeed_input_pid(void)
{
    return input < 0 ? 0 : (uint64_t)input;
}

static int attach(struct padfeed *f)
{
    struct pad_attach a = { .op = PAD_ATTACH, .driver_slot = f->driver_slot, .info = f->info };
    int64_t id = call(&a, sizeof a);
    f->id = id >= 0 ? (int)id : -1;
    wait_for_input(f, f->id < 0);
    return f->id;
}

void padfeed_tick(void)
{
    static int64_t next;
    int64_t now = sys_clock();
    if (now < next)
        return;
    next = now + 1000000000LL;
    for (int i = 0; i < WAITING; i++)
        if (waiting[i] && attach(waiting[i]) >= 0 && waiting[i]->have) {
            struct padfeed *f = waiting[i];
            struct pad_feed m = { .op = PAD_FEED, .id = (uint32_t)f->id, .raw = f->last };
            call(&m, sizeof m);
        }
}

void padfeed_init(struct padfeed *f, const struct pad_info *info, uint32_t driver_slot)
{
    memset(f, 0, sizeof *f);
    f->id = -1;
    f->info = *info;
    f->driver_slot = driver_slot;
    attach(f);
}

void padfeed_state(struct padfeed *f, const struct pad_raw *r)
{
    if (f->have && !memcmp(&f->last, r, sizeof *r) && f->id >= 0)
        return;                         /* nothing changed */
    f->last = *r;
    f->have = 1;
    if (f->id < 0 && attach(f) < 0)
        return;
    struct pad_feed m = { .op = PAD_FEED, .id = (uint32_t)f->id, .raw = *r };
    if (call(&m, sizeof m) == RAT_ENOENT && attach(f) >= 0) {
        m.id = (uint32_t)f->id;         /* inputd started again: a new id */
        call(&m, sizeof m);
    }
}

void padfeed_detach(struct padfeed *f)
{
    if (f->id >= 0) {
        struct pad_request rq = { .op = PAD_DETACH, .id = (uint32_t)f->id };
        call(&rq, sizeof rq);
    }
    f->id = -1;
    wait_for_input(f, 0);
}
