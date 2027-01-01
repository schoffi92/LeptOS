/*
 * midi.c - USB MIDI devices for xhcid (USB Device Class Definition for MIDI
 * Devices 1.0): keyboards, pads, foot controllers, interfaces with sockets.
 *
 * A MIDI interface is a "MIDIStreaming" one (class 1, subclass 3) with an
 * endpoint IN, one OUT, or both; bulk, or interrupt with a few devices. What
 * passes are packets of four bytes, as many as fit a transfer.
 *
 * IN: SLOTS transfers are always queued, so a device never waits for us.
 * What comes gets the time and a number, and stays in a ring for the
 * readers. A reader asks for "number N and after"; if there is none yet, the
 * call is kept until one comes. Nothing else is kept about readers, so one
 * that ends leaves nothing behind but, for a second at most, a call.
 *
 * OUT: a call's packets go into a transfer of their own. If the device does
 * not take them, the slots fill up and the call is told how many it took.
 */
#include "rat.h"
#include <rat/midi.h>
#include "midi.h"
#include "xhc.h"

#define SLOTS     8
#define PAGE      4096
#define OUT_SIZE  64                    /* bytes of a transfer OUT */
#define OUT_SLOTS (PAGE / OUT_SIZE)
#define RING      1024                  /* events kept; a power of two */
#define WAITERS   16
#define FAILURES  5                     /* in a row: given up */

static struct device {
    int used;                           /* 1: seen in the configuration, 2: it runs */
    int dev;
    struct midi_device pub;
    struct pipe in, out;                /* their pages stay for the next device */
    uint32_t done;                      /* transfers IN finished: the next slot */
    uint32_t sent, busy;                /* OUT: the next slot, and how many are on their way */
    int in_halted, out_halted;          /* to be reset from the main loop */
    int failures;
    uint64_t next;                      /* the next event's number */
    struct midi_event event[RING];
} devices[MIDI_DEVICES];

static struct { int used; uint64_t client, next; uint32_t id; int64_t until; } waiters[WAITERS];
static struct midi_events answer;

/* ---- Devices --------------------------------------------------------------- */

int midi_config(int dev, const uint8_t *c, int len)
{
    struct device *d = NULL;
    for (int i = 0; i < MIDI_DEVICES && !d; i++)
        if (!devices[i].used)
            d = &devices[i];
    struct pipe *last = NULL;           /* the endpoint just seen */
    uint8_t in = 0, out = 0;
    int ours = 0;
    for (int i = 0; i + 2 <= len && c[i] >= 2 && i + c[i] <= len; i += c[i]) {
        const uint8_t *p = c + i;
        if (p[1] == 4 && p[0] >= 9) {           /* an interface; its first setting only */
            ours = p[5] == 1 && p[6] == 3 && p[3] == 0;
            last = NULL;
            if (ours && !d) {
                rat_printf("xhcid: %s: a MIDI device, but %d are in already\n", xhc_where(dev), MIDI_DEVICES);
                return 0;
            }
        } else if (p[1] == 5 && p[0] >= 7 && ours) {
            uint8_t type = p[3] & 3;
            uint16_t mps = (uint16_t)((p[4] | p[5] << 8) & 0x7FF);
            last = NULL;
            if (type < 2 || !mps || mps > PAGE / SLOTS || !(p[2] & 15) || (p[2] & 0x80 ? in : out))
                continue;
            last = p[2] & 0x80 ? &d->in : &d->out;
            last->ep = p[2];
            last->type = type;
            last->mps = mps;
            last->interval = p[6];
            if (p[2] & 0x80)
                in = 1;                 /* cables: 1, unless it says so next */
            else
                out = 1;
        } else if (p[1] == 0x25 && p[0] >= 4 && p[2] == 1 && last && p[3] && p[3] <= 16) {
            if (last == &d->in)
                in = p[3];
            else
                out = p[3];
        }
    }
    if (!in && !out)
        return 0;
    if (!in)
        d->in.ep = 0;
    if (!out)
        d->out.ep = 0;
    d->pub.ins = in;
    d->pub.outs = out;
    d->dev = dev;
    d->used = 1;
    return 1;
}

static struct device *of(int dev)
{
    for (int i = 0; i < MIDI_DEVICES; i++)
        if (devices[i].used && devices[i].dev == dev)
            return &devices[i];
    return NULL;
}

static void listen(struct device *d)
{
    d->done = 0;
    for (uint32_t k = 0; k < SLOTS; k++)
        xhc_pipe_queue(d->dev, &d->in, k * (PAGE / SLOTS), d->in.mps);
}

void midi_attach(int dev)
{
    static uint32_t last_id;
    struct device *d = of(dev);
    if (!d)
        return;
    struct pipe *p[2];
    int n = 0;
    if (d->in.ep)
        p[n++] = &d->in;
    if (d->out.ep)
        p[n++] = &d->out;
    if (xhc_pipe_open(dev, p, n) < 0) {
        d->used = 0;
        return;
    }
    d->sent = d->busy = 0;
    d->in_halted = d->out_halted = d->failures = 0;
    d->next = 0;
    d->pub.id = ++last_id;
    rat_snprintf(d->pub.name, sizeof d->pub.name, "%s", xhc_name(dev));
    rat_snprintf(d->pub.where, sizeof d->pub.where, "%s", xhc_where(dev));
    d->used = 2;
    if (d->in.ep)
        listen(d);
    rat_printf("xhcid: %s: MIDI ready: '%s', %u in, %u out\n", d->pub.where, d->pub.name,
               d->pub.ins, d->pub.outs);
}

void midi_detach(int dev)
{
    struct device *d = of(dev);
    if (d)
        d->used = 0;                    /* midi_tick tells those who wait */
}

/* ---- What comes and goes ----------------------------------------------------- */

static int dci_of(const struct pipe *p)
{
    return 2 * (p->ep & 15) + (p->ep >> 7);
}

int midi_event(int dev, int dci, int code, uint32_t residue)
{
    struct device *d = of(dev);
    if (!d || d->used != 2)
        return 0;
    int in = d->in.ep && dci == dci_of(&d->in);
    if (!in && !(d->out.ep && dci == dci_of(&d->out)))
        return 0;
    if (code != XHC_SUCCESS && code != XHC_SHORT) {
        /* The endpoint has stopped, with all that was queued on it. (Several
           events may tell so.) */
        if (in ? !d->in_halted : !d->out_halted)
            rat_printf("xhcid: %s: MIDI transfer %s failed (code %d)\n", d->pub.where, in ? "in" : "out", code);
        *(in ? &d->in_halted : &d->out_halted) = 1;
        return 1;
    }
    d->failures = 0;
    if (!in) {
        d->busy -= d->busy > 0;
        return 1;
    }
    const uint32_t at = d->done++ % SLOTS * (PAGE / SLOTS);
    const uint8_t *b = (const uint8_t *)d->in.buf.v + at;
    const uint32_t bytes = residue <= d->in.mps ? d->in.mps - residue : 0;
    const int64_t now = sys_clock();
    for (uint32_t i = 0; i + 4 <= bytes; i += 4) {
        if (!midi_bytes(b + i))
            continue;                   /* some devices fill a packet up with zeros */
        struct midi_event *e = &d->event[d->next++ % RING];
        e->time = now;
        memcpy(e->packet, b + i, 4);
        e->reserved = 0;
    }
    xhc_pipe_queue(dev, &d->in, at, d->in.mps);
    return 1;
}

/* ---- The service -------------------------------------------------------------- */

static struct device *by_id(uint32_t id)
{
    for (int i = 0; i < MIDI_DEVICES; i++)
        if (devices[i].used == 2 && devices[i].pub.id == id)
            return &devices[i];
    return NULL;
}

static void reply_status(uint64_t client, int64_t status, uint32_t count)
{
    memset(&answer, 0, offsetof(struct midi_events, event));
    answer.status = status;
    answer.count = count;
    sys_reply(client, &answer, offsetof(struct midi_events, event));
}

/* The events from number `next` on. */
static void reply_events(uint64_t client, const struct device *d, uint64_t next)
{
    uint64_t oldest = d->next > RING ? d->next - RING : 0;
    if (next > d->next)
        next = d->next;                 /* MIDI_NOW */
    answer.status = 0;
    answer.lost = next < oldest ? (uint32_t)(oldest - next) : 0;
    if (next < oldest)
        next = oldest;
    answer.count = 0;
    while (next < d->next && answer.count < MIDI_EVENTS_MAX)
        answer.event[answer.count++] = d->event[next++ % RING];
    answer.next = next;
    sys_reply(client, &answer, offsetof(struct midi_events, event) + answer.count * sizeof answer.event[0]);
}

static void read_call(uint64_t client, const struct midi_request *rq)
{
    const struct device *d = by_id(rq->id);
    if (!d || !d->in.ep) {
        reply_status(client, d ? RAT_EINVAL : RAT_ENOENT, 0);
        return;
    }
    if (rq->next != d->next || !rq->wait_ms) {
        reply_events(client, d, rq->next);
        return;
    }
    for (int i = 0; i < WAITERS; i++)
        if (!waiters[i].used) {
            waiters[i].used = 1;
            waiters[i].client = client;
            waiters[i].next = rq->next;
            waiters[i].id = rq->id;
            waiters[i].until = sys_clock() + (int64_t)(rq->wait_ms < MIDI_WAIT_MAX ? rq->wait_ms : MIDI_WAIT_MAX) * 1000000;
            return;
        }
    reply_status(client, RAT_EFULL, 0);
}

static void write_call(uint64_t client, const struct midi_request *rq, const uint8_t *packets)
{
    struct device *d = by_id(rq->id);
    if (!d || !d->out.ep) {
        reply_status(client, d ? RAT_EINVAL : RAT_ENOENT, 0);
        return;
    }
    const uint32_t most = (d->out.mps < OUT_SIZE ? d->out.mps : OUT_SIZE) / 4;
    uint32_t done = 0;
    while (done < rq->count && most && d->busy < OUT_SLOTS && !d->out_halted) {
        const uint32_t n = rq->count - done < most ? rq->count - done : most, at = d->sent++ % OUT_SLOTS * OUT_SIZE;
        memcpy((uint8_t *)d->out.buf.v + at, packets + done * 4, n * 4);
        xhc_pipe_queue(d->dev, &d->out, at, n * 4);
        d->busy++;
        done += n;
    }
    reply_status(client, 0, done);
}

int midi_call(uint64_t client, const uint8_t *call, uint64_t len)
{
    struct midi_request rq;
    if (len < sizeof(uint32_t))
        return 0;
    memcpy(&rq.op, call, sizeof rq.op);
    if (rq.op < MIDI_LIST || rq.op > MIDI_WRITE)
        return 0;
    if (len < sizeof rq) {
        reply_status(client, RAT_EINVAL, 0);
        return 1;
    }
    memcpy(&rq, call, sizeof rq);
    if (rq.op == MIDI_LIST) {
        static struct midi_list l;
        memset(&l, 0, sizeof l);
        for (int i = 0; i < MIDI_DEVICES; i++)
            if (devices[i].used == 2)
                l.device[l.count++] = devices[i].pub;
        sys_reply(client, &l, sizeof l);
    } else if (rq.op == MIDI_READ) {
        read_call(client, &rq);
    } else if (rq.count > MIDI_EVENTS_MAX || len < sizeof rq + rq.count * 4u) {
        reply_status(client, RAT_EINVAL, 0);
    } else {
        write_call(client, &rq, call + sizeof rq);
    }
    return 1;
}

void midi_tick(void)
{
    for (int i = 0; i < MIDI_DEVICES; i++) {
        struct device *d = &devices[i];
        if (d->used != 2 || (!d->in_halted && !d->out_halted))
            continue;
        if (++d->failures == FAILURES)
            rat_printf("xhcid: %s: MIDI given up, until it is plugged in again\n", d->pub.where);
        if (d->failures >= FAILURES) {
            d->used = 0;
            continue;
        }
        if (d->in_halted) {
            d->in_halted = 0;
            xhc_pipe_reset(d->dev, &d->in);
            listen(d);
        }
        if (d->out_halted) {
            d->out_halted = 0;
            xhc_pipe_reset(d->dev, &d->out);
            d->busy = 0;
        }
    }
    const int64_t now = sys_clock();
    for (int i = 0; i < WAITERS; i++) {
        if (!waiters[i].used)
            continue;
        const struct device *d = by_id(waiters[i].id);
        if (d && d->next == waiters[i].next && now < waiters[i].until)
            continue;
        waiters[i].used = 0;
        if (d)
            reply_events(waiters[i].client, d, waiters[i].next);
        else
            reply_status(waiters[i].client, RAT_ENOENT, 0);
    }
}
