/*
 * xhcid - the USB host controller driver (xHCI, USB 1.1 to 3.x).
 *
 * The kernel finds the first xHCI controller on the PCI bus, turns on its
 * memory space and bus mastering, and maps its registers (BAR0) at
 * regs_vbase before starting us: main(regs_vbase, irq). Where the controller
 * can send message-signalled interrupts, irq is their number and we wake up
 * when something happened. We look all the same, every 10 to 20 ms; with irq 0
 * that is all we do.
 *
 * xHCI in brief. The registers come in four blocks: capabilities (what
 * the controller can do, and where the other blocks are), operational
 * (start, stop, reset, and the root hub's ports), runtime (the event
 * ring's registers) and the doorbells. Everything else lives in memory
 * the driver hands the controller:
 *   - the device context base address array (DCBAA): for each device
 *     slot, the address of its device context (slot and endpoint state,
 *     which the controller keeps);
 *   - the command ring: commands to the controller (Enable Slot, Address
 *     Device, Configure Endpoint...), rung on doorbell 0;
 *   - one transfer ring per endpoint, rung on the device's doorbell;
 *   - the event ring, where the controller reports completed commands,
 *     transfers, and port changes.
 * Rings are arrays of 16-byte TRBs. Each TRB has a cycle bit: the
 * producer writes it with its current cycle state, so the consumer can
 * tell a fresh entry from a stale one; at the end of a ring a link TRB
 * leads back to the start, and the cycle state flips.
 *
 * Setting a device up (USB 2 port): reset the port; Enable Slot (the
 * controller gives a slot id); Address Device with an input context (the
 * slot's speed and root port, endpoint 0's ring and max packet size);
 * then control transfers on endpoint 0: GET_DESCRIPTOR (device,
 * configuration, strings) and SET_CONFIGURATION. A USB 3 port enables
 * itself when a device connects.
 *
 * Keyboards and mice (HID boot interfaces, hid.c): after SET_CONFIGURATION,
 * SET_PROTOCOL (boot) and SET_IDLE (report changes only); Configure
 * Endpoint gives their interrupt IN endpoints a transfer ring each, and
 * one transfer is always queued on it: the device answers when it has a
 * report (a key or a movement), the controller puts a transfer event on
 * the event ring, we hand the report to hid.c and queue the next one.
 *
 * Hubs (class 9): the hub descriptor gives the number of ports; the
 * controller is told the slot is a hub (Configure Endpoint, the slot's Hub
 * flag and port count; a USB 3 hub also gets SET_HUB_DEPTH); its ports are
 * powered and then asked for their status (GET_STATUS) every HUB_POLL_MS.
 * A device behind a hub is reset by the hub (SET_FEATURE PORT_RESET) and
 * set up as on a root port, with a route string (the hub port for each
 * tier, 4 bits each) and, for a low- or full-speed device behind a
 * high-speed hub, the hub's transaction translator.
 *
 * Storage (class 8, SCSI commands over Bulk-Only Transport, stor.c):
 * Configure Endpoint gives the interface's bulk IN and OUT endpoints a
 * transfer ring each. A transfer is one TD: normal TRBs, one per page,
 * chained; the last asks for an event. A stalled endpoint is halted in
 * the controller too: Reset Endpoint, a new dequeue pointer past the TD,
 * and CLEAR_FEATURE(ENDPOINT_HALT) on the device bring it back. The units
 * are served on "usb" (rat/usb.h); usbstor turns each into a block device.
 *
 * Sound cards (class 1, sound.c): isochronous endpoints, whose transfers (one
 * Isoch TRB each) the controller moves at every interval, late or not. They
 * must be queued before their time comes: so whoever waits here (wait_event,
 * idle) goes on handling events.
 *
 * MIDI devices (class 1, subclass 3, midi.c): a bulk or interrupt endpoint in
 * each direction, several transfers IN always queued.
 *
 * Plugging in and out: a root port says so with a Port Status Change
 * event, a hub's port in its status. A device that went is removed with
 * everything behind it (its held keys let go, Disable Slot); one that came
 * is set up. Port events arrive in the middle of other work (a control
 * transfer waiting for its event), so they are only noted there and
 * handled from the main loop.
 */

#include "rat.h"
#include "hid.h"
#include "stor.h"
#include "pad.h"
#include "xbox.h"
#include "padfeed.h"
#include "sound.h"
#include "xhc.h"
#include "midi.h"

/* Capability registers. */
#define CAP_CAPLENGTH  0x00     /* byte */
#define CAP_HCSPARAMS1 0x04
#define CAP_HCSPARAMS2 0x08
#define CAP_HCCPARAMS1 0x10
#define CAP_DBOFF      0x14
#define CAP_RTSOFF     0x18

/* Operational registers (from CAPLENGTH). */
#define OP_USBCMD   0x00
#define OP_USBSTS   0x04
#define OP_PAGESIZE 0x08
#define OP_CRCR     0x18
#define OP_DCBAAP   0x30
#define OP_CONFIG   0x38
#define OP_PORTSC(n) (0x400 + 0x10 * ((n) - 1))

#define CMD_RS    (1u << 0)
#define CMD_HCRST (1u << 1)
#define CMD_INTE  (1u << 2)
#define CRCR_CA   (1u << 2)     /* command abort */
#define CRCR_CRR  (1u << 3)     /* the command ring is running */
#define STS_HCH   (1u << 0)
#define STS_EINT  (1u << 3)
#define STS_CNR   (1u << 11)

/* PORTSC bits. */
#define PORT_CCS  (1u << 0)     /* a device is connected */
#define PORT_PED  (1u << 1)     /* enabled (writing 1 disables it!) */
#define PORT_PR   (1u << 4)     /* reset */
#define PORT_PP   (1u << 9)     /* power */
#define PORT_PRC  (1u << 21)    /* reset done (write 1 to clear) */
#define PORT_WPR  (1u << 31)    /* warm reset (USB 3) */
#define PORT_CSC  (1u << 17)    /* connected or disconnected (write 1 to clear) */
#define PORT_CHANGES 0x00FE0000u    /* the RW1C change bits, 17-23 */
/* The bits to write back unchanged: read-only and read-write-sticky,
   never PED and never a change bit (both clear on a 1). */
#define PORT_KEEP (0x1u | 0x8u | 0x3C00u | 0x01000000u | 0x40000000u | \
                   0x1E0u | PORT_PP | 0xC000u | 0x0E000000u)

/* Runtime registers: interrupter 0. */
#define RT_IR0     0x20
#define IR_IMAN    0x00
#define IR_IMOD    0x04
#define IR_ERSTSZ  0x08
#define IR_ERSTBA  0x10
#define IR_ERDP    0x18

/* TRB types. */
#define TRB_NORMAL     1
#define TRB_SETUP      2
#define TRB_DATA       3
#define TRB_STATUS     4
#define TRB_ISOCH      5
#define TRB_LINK       6
#define TRB_ENABLE_SLOT 9
#define TRB_DISABLE_SLOT 10
#define TRB_ADDRESS_DEV 11
#define TRB_CONFIG_EP  12
#define TRB_EVAL_CTX   13
#define TRB_RESET_EP   14
#define TRB_STOP_EP    15
#define TRB_SET_DEQ    16
#define TRB_EV_TRANSFER 32
#define TRB_EV_COMMAND  33
#define TRB_EV_PORT     34

#define CC_SUCCESS 1
#define CC_STALL   6
#define CC_SHORT   13

#define PAGE      4096
#define RING_TRBS 256           /* one page; the last is the link */
#define EVENT_TRBS 1024
#define MAX_DEVS  16
#define HUB_POLL_MS 250
#define TRIES     3             /* setting up a device that fails: then not until it is replugged */
#define HUB_PORTS 15            /* a route string tier holds 4 bits */

static volatile uint8_t *cap, *op, *rt;
static volatile uint32_t *db;
static uint32_t max_slots, max_ports, ctx_size;
static uint8_t port_major[256];         /* 2 or 3, from the protocol caps */

static uint32_t rd(volatile uint8_t *b, uint32_t off) { return *(volatile uint32_t *)(b + off); }
static void wr(volatile uint8_t *b, uint32_t off, uint32_t v) { *(volatile uint32_t *)(b + off) = v; }
static void wr64(volatile uint8_t *b, uint32_t off, uint64_t v)
{
    wr(b, off, (uint32_t)v);
    wr(b, off + 4, (uint32_t)(v >> 32));
}

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static int page_alloc(struct page *pg)
{
    struct rat_dma d;
    if (sys_dma_alloc(PAGE, &d) < 0)
        return -1;
    memset((void *)d.vaddr, 0, PAGE);
    pg->v = (void *)d.vaddr;
    pg->p = d.paddr;
    return 0;
}

/* Wait until (reg & mask) == want, at most ms milliseconds. */
static int wait_reg(volatile uint8_t *b, uint32_t off, uint32_t mask, uint32_t want, uint32_t ms)
{
    for (uint32_t t = 0; t <= ms; t++) {
        if ((rd(b, off) & mask) == want)
            return 0;
        sys_sleep(1);
    }
    return -1;
}

/* Zeroed memory for a ring of several pages: such a ring must not cross a
   64 KiB boundary (bytes: a power of two up to that). */
static int ring_alloc(uint32_t bytes, struct page *pg)
{
    struct rat_dma d;
    if (sys_dma_alloc(2 * (uint64_t)bytes, &d) < 0)
        return -1;
    memset((void *)d.vaddr, 0, 2 * (size_t)bytes);
    uint64_t skip = (d.paddr & 0xFFFF) + bytes > 0x10000 ? 0x10000 - (d.paddr & 0xFFFF) : 0;
    pg->v = (void *)(d.vaddr + skip);
    pg->p = d.paddr + skip;
    return 0;
}

/* ---- rings ---- */

/* Set a ring up: on new memory, or on what it had (cleared). */
static int ring_init(struct ring *r)
{
    if (!r->size)
        r->size = RING_TRBS;
    if (r->trb) {
        memset((void *)r->trb, 0, r->size * 16u);
    } else {
        struct page pg;
        if ((r->size == RING_TRBS ? page_alloc(&pg) : ring_alloc(r->size * 16u, &pg)) < 0)
            return -1;
        r->trb = pg.v;
        r->phys = pg.p;
    }
    r->idx = 0;
    r->cycle = 1;
    /* The link TRB at the end: back to the start, flipping the cycle. */
    volatile uint32_t *l = r->trb + (r->size - 1) * 4;
    l[0] = (uint32_t)r->phys;
    l[1] = (uint32_t)(r->phys >> 32);
    l[2] = 0;
    l[3] = TRB_LINK << 10 | 1u << 1;    /* toggle cycle; cycle bit 0 for now */
    return 0;
}

/* Put a TRB on the ring; its physical address. */
static uint64_t ring_push(struct ring *r, uint32_t p0, uint32_t p1, uint32_t status, uint32_t control)
{
    volatile uint32_t *t = r->trb + r->idx * 4;
    uint64_t at = r->phys + r->idx * 16u;
    t[0] = p0;
    t[1] = p1;
    t[2] = status;
    barrier();
    t[3] = control | r->cycle;
    if (++r->idx == r->size - 1) {
        volatile uint32_t *l = r->trb + (r->size - 1) * 4;
        barrier();
        /* Hand the link over; in the middle of a TD (a chained TRB before
           it) the link is part of the TD and is chained too. */
        l[3] = (l[3] & ~(1u | 1u << 4)) | (control & 1u << 4) | r->cycle;
        r->idx = 0;
        r->cycle ^= 1;
    }
    return at;
}

static struct ring cmd_ring;

/* The event ring: one segment. */
static volatile uint32_t *ev;
static uint64_t ev_phys;
static uint32_t ev_idx, ev_cycle = 1;

struct event {
    uint64_t param;
    uint32_t status, control;
};

static int ev_type(const struct event *e) { return (e->control >> 10) & 0x3F; }
static int ev_code(const struct event *e) { return e->status >> 24; }
static int ev_slot(const struct event *e) { return e->control >> 24; }
static int ev_dci(const struct event *e) { return (e->control >> 16) & 0x1F; }

static void port_event(uint32_t port);
static void hid_event(const struct event *e);
static void remove_device(int i);
static int setup_device(int parent, int pport, int root_port, uint32_t route, int depth, int speed);

static uint8_t irq;                     /* ours, or 0: we only look */
static int interrupts;                  /* it has come at least once */

/* Messages that came while we waited for a transfer: message() has them
   later, from the main loop (they may need a transfer themselves). */
#define HELD_MAX 16
static struct { int64_t from; struct rat_message m; } held[HELD_MAX];
static int nheld;

static int is_interrupt(int64_t from, const struct rat_message *m)
{
    if (from != RAT_KERNEL_PID || m->type != RAT_MSG_IRQ)
        return 0;
    interrupts = 1;
    wr(op, OP_USBSTS, STS_EINT);
    wr(rt, RT_IR0 + IR_IMAN, 3);        /* seen; the next one may come */
    sys_irq_ack(irq);
    return 1;
}

/* Nothing to do until the controller has something, or a millisecond (without
   interrupts: a timer tick) has passed. */
static void nap(void)
{
    struct rat_message m;
    if (!irq || nheld == HELD_MAX) {
        sys_sleep(1);
        return;
    }
    int64_t from = sys_receive_timeout(&m, 1);
    if (from >= 0 && !is_interrupt(from, &m)) {
        /* Of a pad's rumbles only the newest counts: a program that sends
           them without end must not fill the list. */
        for (int i = 0; m.type == PAD_MSG_RUMBLE && i < nheld; i++)
            if (held[i].from == from && held[i].m.type == PAD_MSG_RUMBLE &&
                ((const struct pad_rumble_msg *)held[i].m.data)->driver_slot ==
                    ((const struct pad_rumble_msg *)m.data)->driver_slot) {
                held[i].m = m;
                return;
            }
        held[nheld].from = from;
        held[nheld++].m = m;
    }
}

/* The next event, if there is one (1), else 0. */
static int next_event(struct event *e)
{
    volatile uint32_t *t = ev + ev_idx * 4;
    if ((t[3] & 1) != ev_cycle)
        return 0;
    barrier();
    e->param = t[0] | (uint64_t)t[1] << 32;
    e->status = t[2];
    e->control = t[3];
    if (++ev_idx == EVENT_TRBS) {
        ev_idx = 0;
        ev_cycle ^= 1;
    }
    wr64(rt, RT_IR0 + IR_ERDP, (ev_phys + ev_idx * 16u) | 1u << 3);    /* EHB: write 1 */
    return 1;
}

/* What an event may belong to: one command, or the TRBs of one transfer on
   endpoint dci of a slot. An event that names another TRB is about an
   earlier transfer (one we had given up, or the second event of a short
   one): taken for ours, every answer after it would be one behind. */
struct wanted {
    int slot, dci;              /* a transfer's; slot 0: a command */
    const uint64_t *trb;
    int n;
    int root_port;              /* a transfer: over once nothing is connected there */
};

static int is_wanted(const struct wanted *w, const struct event *e)
{
    if (ev_type(e) != (w->slot ? TRB_EV_TRANSFER : TRB_EV_COMMAND) ||
        (w->slot && (ev_slot(e) != w->slot || ev_dci(e) != w->dci)))
        return 0;
    for (int i = 0; i < w->n; i++)
        if (w->trb[i] == e->param)
            return 1;
    return w->slot && !e->param;        /* an error that names no TRB */
}

/* Wait (at most ms) for a wanted event. Others are handled (port changes,
   HID reports, sound) or dropped on the way. 0, or -1: a time-out, or the
   device was pulled out. */
static int wait_event(const struct wanted *w, struct event *out, uint32_t ms)
{
    int64_t end = sys_clock() + (int64_t)ms * 1000000;
    for (;;) {
        struct event e;
        if (!next_event(&e)) {
            if (sys_clock() > end ||
                (w->root_port && !(rd(op, OP_PORTSC((uint32_t)w->root_port)) & PORT_CCS)))
                return -1;
            nap();
            continue;
        }
        if (ev_type(&e) == TRB_EV_PORT) {
            port_event((uint32_t)(e.param >> 24) & 0xFF);
            continue;
        }
        if (is_wanted(w, &e)) {
            *out = e;
            return 0;
        }
        if (ev_type(&e) == TRB_EV_TRANSFER && ev_dci(&e) != 1)
            hid_event(&e);              /* a keyboard or mouse report (else nothing) */
    }
}

/* Wait, with events handled meanwhile: sound goes on, keys are heard. */
static void idle(uint32_t ms)
{
    int64_t end = sys_clock() + (int64_t)ms * 1000000;
    do {
        struct event e;
        while (next_event(&e)) {
            if (ev_type(&e) == TRB_EV_PORT)
                port_event((uint32_t)(e.param >> 24) & 0xFF);
            else if (ev_type(&e) == TRB_EV_TRANSFER)
                hid_event(&e);
        }
        nap();
    } while (sys_clock() < end);
}

/* Run a command; its completion code (and *slot_out the slot id), or -1. */
static int command(uint32_t p0, uint32_t p1, uint32_t status, uint32_t control, int *slot_out)
{
    uint64_t at = ring_push(&cmd_ring, p0, p1, status, control);
    barrier();
    db[0] = 0;
    struct event e;
    struct wanted w = { .trb = &at, .n = 1 };
    if (wait_event(&w, &e, 1000) < 0) {
        /* Abort it (CRCR's CA), or it might still use its context page when
           that is another device's. The ring stops behind it and goes on
           with the next command. (Were it stopped already, the address we
           write would count: where our next command goes.) */
        print("xhcid: a command got no answer: aborted\n");
        wr64(op, OP_CRCR, (cmd_ring.phys + cmd_ring.idx * 16u) | cmd_ring.cycle | CRCR_CA);
        wait_reg(op, OP_CRCR, CRCR_CRR, 0, 1000);
        return -1;
    }
    if (slot_out)
        *slot_out = ev_slot(&e);
    return ev_code(&e);
}

/* ---- devices ---- */

/* A HID interface's interrupt IN endpoint: a boot keyboard or mouse, or
   (pad.c) a pad or joystick. */
struct hid {
    int kind;                   /* 1 keyboard, 2 mouse, 3 another HID device (a pad?),
                                   4 an Xbox controller (xbox.c) */
    int pad;                    /* kind 3: its pad.c slot; kind 4: its xbox.c slot */
    int xbox;                   /* kind 4: XBOX_360 or XBOX_ONE */
    /* kind 4: the interrupt OUT endpoint too (packets to the pad); its
       page holds 64 buffers of 64 bytes, used in turn */
    uint8_t out_ep, out_interval;
    uint16_t out_mps;
    int out_dci, out_next;
    struct ring out_ring;
    struct page out_buf;
    uint16_t rdesc_len;         /* kind 3: its report descriptor's length */
    uint8_t iface, ep, interval;
    uint16_t mps;
    int dci;                    /* its device context index: 2 * number + 1 */
    struct ring ring;
    struct page buf;
    struct hid_keyboard kbd;
    uint8_t leds, leds_pending;
    int broken;
    int halted;                 /* failed: to be recovered from the main loop */
    int out_halted;             /* the same for the OUT endpoint */
    int failures;               /* in a row; at 3 it is given up (broken) */
};

#define MAX_HIDS 4

/* A bulk endpoint of a storage interface. */
struct bulk {
    uint8_t ep, burst;          /* address; SuperSpeed: packets per burst - 1 */
    uint16_t mps;
    int dci;
    struct ring ring;
};

struct dev {
    int used, slot, speed;
    int root_port;              /* the root hub port it is on, or behind */
    uint32_t route;             /* route string: a hub port per tier, 4 bits each */
    int depth;                  /* hubs between it and the root hub */
    int parent, parent_port;    /* the hub (devs index) and its port; -1: a root port */
    char where[24];             /* "port 5", "port 5.1": for the log */
    char name[48];
    char manu[48];              /* its maker, as it says */
    int replug;                 /* a HID endpoint gave up: set it up again */
    uint16_t vendor, product;   /* USB ids */
    /* Kept from one device to the next one in this entry: there is no
       dma_free, and the pages fit any device. */
    struct page in_ctx, dev_ctx, buf;
    struct ring ep0;
    uint32_t mps0;
    struct hid hid[MAX_HIDS];
    int nhid;
    int stor;                   /* a mass storage interface (Bulk-Only): */
    uint8_t stor_iface, stor_sub;   /* its number and subclass */
    struct bulk bin, bout;      /* its endpoints */
    int hub_ports;              /* a hub: its ports (0: not a hub) */
    uint32_t hub_seen;          /* a hub: the ports with a device set up, a bit each */
    uint8_t hub_fails[HUB_PORTS + 1];   /* a hub: how often a port's device was not set up */
    int tt_slot, tt_port;       /* low and full speed: the hub that translates for it
                                   (the nearest high-speed one), and its port there */
    int new_stor;               /* storage configured, its units not looked at yet */
    int sound;                  /* it has sound streams: 1; 2: sound.c cannot use it */
};
static struct dev devs[MAX_DEVS];
static volatile uint64_t *dcbaa;

/* An endpoint that halted (a stall, an error) or that we stopped (a
   transfer that never ended): the controller is told to let it go and to
   carry on after what is on the ring now; halted, the device is told too. */
static void ep_recover(struct dev *d, int dci, struct ring *r, int halted)
{
    uint32_t to = (uint32_t)dci << 16 | (uint32_t)d->slot << 24;
    command(0, 0, 0, (halted ? TRB_RESET_EP : TRB_STOP_EP) << 10 | to, NULL);
    uint64_t at = r->phys + r->idx * 16u;
    command((uint32_t)at | r->cycle, (uint32_t)(at >> 32), 0, TRB_SET_DEQ << 10 | to, NULL);
}

static volatile uint32_t *ctx(struct page *pg, int i)      /* context i (0: input control) */
{
    return (volatile uint32_t *)((uint8_t *)pg->v + i * ctx_size);
}

/* A page for an entry: the one it had, cleared, or a new one. */
static int page_get(struct page *pg)
{
    if (!pg->v)
        return page_alloc(pg);
    memset(pg->v, 0, PAGE);
    return 0;
}

/* A control transfer on endpoint 0; data (wLength bytes at most PAGE) in
   or out of d->buf. Bytes moved, or -1. */
static int control(struct dev *d, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                   uint16_t length)
{
    int in = type & 0x80, n = 0;
    uint32_t trt = length ? (in ? 3u : 2u) : 0u, left = 0;
    uint64_t at[3];
    at[n++] = ring_push(&d->ep0, type | (uint32_t)req << 8 | (uint32_t)value << 16,
              index | (uint32_t)length << 16, 8, TRB_SETUP << 10 | 1u << 6 | trt << 16);
    if (length)
        at[n++] = ring_push(&d->ep0, (uint32_t)d->buf.p, (uint32_t)(d->buf.p >> 32), length,
                            TRB_DATA << 10 | (in ? 1u << 16 | 1u << 2 : 0));   /* ISP */
    at[n++] = ring_push(&d->ep0, 0, 0, 0, TRB_STATUS << 10 | 1u << 5 | (length && in ? 0 : 1u << 16));
    barrier();
    db[d->slot] = 1;                    /* endpoint 0's context index */
    struct event e;
    struct wanted w = { .slot = d->slot, .dci = 1, .trb = at, .n = n, .root_port = d->root_port };
    for (;;) {
        if (wait_event(&w, &e, 1000) < 0) {
            ep_recover(d, 1, &d->ep0, 0);       /* it must not end later, in the next one */
            return -1;
        }
        int cc = ev_code(&e);
        if (cc != CC_SUCCESS && cc != CC_SHORT) {
            /* A stall is "not supported" (a request the device does not
               know); an error on the wire halts endpoint 0 as well, until
               it is reset. The rest of the transfer's TRBs are skipped with
               the new dequeue pointer. */
            ep_recover(d, 1, &d->ep0, 1);
            return -1;
        }
        if (length && e.param == at[1]) {       /* less data than asked for: how much less */
            left = e.status & 0xFFFFFF;
            continue;                           /* the status stage follows */
        }
        return left < length ? length - (int)left : 0;
    }
}

static int get_descriptor(struct dev *d, uint8_t type, uint8_t index, uint16_t lang, uint16_t len)
{
    return control(d, 0x80, 6, (uint16_t)(type << 8 | index), lang, len);
}

/* String descriptor i as ASCII into out ('?' for the rest); "" if none. */
static void get_string(struct dev *d, uint8_t i, char *out, int size)
{
    out[0] = '\0';
    if (!i)
        return;
    int n = get_descriptor(d, 3, i, 0x0409, 255);
    const uint8_t *s = d->buf.v;
    if (n < 2)
        return;
    int len = s[0] < n ? s[0] : n, k = 0;
    for (int j = 2; j + 1 < len && k < size - 1; j += 2)
        out[k++] = s[j + 1] || s[j] < 0x20 || s[j] > 0x7E ? '?' : (char)s[j];
    out[k] = '\0';
}

static const char *speed_name(int speed)
{
    switch (speed) {
    case 1: return "full speed (12 Mbit/s)";
    case 2: return "low speed (1.5 Mbit/s)";
    case 3: return "high speed (480 Mbit/s)";
    case 4: return "SuperSpeed (5 Gbit/s)";
    case 5: return "SuperSpeed+ (10 Gbit/s)";
    }
    return "unknown speed";
}

static const char *class_name(uint8_t cls, uint8_t sub, uint8_t proto)
{
    if (cls == 3 && sub == 1 && proto == 1) return "HID boot keyboard";
    if (cls == 3 && sub == 1 && proto == 2) return "HID boot mouse";
    if (cls == 0xFF && sub == 0x5D && proto == 0x01) return "Xbox 360 controller";
    if (cls == 0xFF && sub == 0x47 && proto == 0xD0) return "Xbox One controller";
    switch (cls) {
    case 1: return "audio";
    case 2: return "communications";
    case 3: return "HID";
    case 7: return "printer";
    case 8: return "mass storage";
    case 9: return "hub";
    case 0x0E: return "video";
    case 0xE0: return "wireless";
    case 0xFF: return "vendor-specific";
    }
    return "other";
}

/* Log the interfaces and endpoints of the configuration in d->buf, and
   note the HID boot keyboards and mice (their first interrupt IN) and the
   first mass storage interface (its bulk IN and OUT). */
/* The next HID entry of a device, cleared (its pages stay). */
static struct hid *hid_new(struct dev *d)
{
    struct hid *h = &d->hid[d->nhid++];
    struct ring ring = h->ring, out_ring = h->out_ring;
    struct page buf = h->buf, out_buf = h->out_buf;
    memset(h, 0, sizeof *h);
    h->ring = ring;
    h->buf = buf;
    h->out_ring = out_ring;
    h->out_buf = out_buf;
    h->pad = -1;
    return h;
}

static void log_config(struct dev *d, int len)
{
    const uint8_t *c = d->buf.v;
    int boot = 0;                       /* the current interface: 1 kbd, 2 mouse, 3 other HID */
    uint16_t rdesc = 0;                 /* its HID descriptor's report descriptor length */
    int xbox = 0;                       /* the current interface is an Xbox pad's */
    struct hid *xh = NULL;              /* and its entry, once an endpoint is seen */
    int stor = 0;                       /* the current interface is the storage one */
    struct bulk *last = NULL;           /* the bulk endpoint just seen */
    uint8_t iface = 0;
    memset(&d->bin, 0, offsetof(struct bulk, ring));
    memset(&d->bout, 0, offsetof(struct bulk, ring));
    d->stor = 0;
    d->sound = 0;
    for (int i = 0; i + 2 <= len && c[i] >= 2; i += c[i]) {
        if (c[i + 1] == 4 && i + 9 <= len) {
            rat_printf("xhcid:   interface %u: class %02x/%02x/%02x, %s\n", c[i + 2],
                       c[i + 5], c[i + 6], c[i + 7], class_name(c[i + 5], c[i + 6], c[i + 7]));
            iface = c[i + 2];
            if (c[i + 5] == 1 && c[i + 6] == 2)
                d->sound = 1;
            boot = c[i + 5] == 3 && c[i + 6] == 1 && (c[i + 7] == 1 || c[i + 7] == 2) &&
                   c[i + 3] == 0 ? c[i + 7] : 0;    /* alternate setting 0 only */
            if (!boot && c[i + 5] == 3 && c[i + 3] == 0)
                boot = 3;                       /* HID, not boot: a pad? (pad.c) */
            xbox = 0;
            if (c[i + 5] == 0xFF && c[i + 3] == 0 && d->nhid < MAX_HIDS) {
                if (c[i + 6] == 0x5D && c[i + 7] == 0x01)
                    xbox = XBOX_360;
                if (c[i + 6] == 0x47 && c[i + 7] == 0xD0 && c[i + 2] == 0)
                    xbox = XBOX_ONE;            /* interface 0: the pad (1 audio, 2 bulk) */
            }
            xh = NULL;
            rdesc = 0;
            /* Mass storage: SCSI commands (subclass 6; 2 and 5 are the
               ATAPI ones, CD drives and floppies), Bulk-Only (protocol
               0x50). The other protocol, CBI, is for old floppy drives. */
            stor = c[i + 5] == 8 && (c[i + 6] == 6 || c[i + 6] == 2 || c[i + 6] == 5) &&
                   c[i + 7] == 0x50 && c[i + 3] == 0 && !d->bin.ep;
            if (stor) {
                d->stor_iface = c[i + 2];
                d->stor_sub = c[i + 6];
            }
            last = NULL;
        } else if (c[i + 1] == 0x21 && i + 9 <= len && c[i + 6] == 0x22) {
            rdesc = (uint16_t)(c[i + 7] | c[i + 8] << 8);    /* HID: the report descriptor's length */
        } else if (c[i + 1] == 0x30 && i + 3 <= len && last) {
            last->burst = c[i + 2];             /* SuperSpeed companion: bMaxBurst */
        } else if (c[i + 1] == 5 && i + 7 <= len && (c[i + 2] & 0xF) &&
                   ((c[i + 4] | c[i + 5] << 8) & 0x7FF)) {      /* (0 bytes a packet: unusable) */
            if (stor && (c[i + 3] & 3) == 2) {
                last = c[i + 2] & 0x80 ? &d->bin : &d->bout;
                last->ep = c[i + 2];
                last->mps = (uint16_t)((c[i + 4] | c[i + 5] << 8) & 0x7FF);
                last->dci = 2 * (c[i + 2] & 0xF) + (c[i + 2] & 0x80 ? 1 : 0);
            }
            if (xbox && (c[i + 3] & 3) == 3) {
                if (!xh) {
                    xh = hid_new(d);
                    xh->kind = 4;
                    xh->xbox = xbox;
                    xh->iface = iface;
                }
                uint16_t mps = (uint16_t)((c[i + 4] | c[i + 5] << 8) & 0x7FF);
                if (c[i + 2] & 0x80) {
                    xh->ep = c[i + 2];
                    xh->mps = mps;
                    xh->interval = c[i + 6];
                    xh->dci = 2 * (xh->ep & 0xF) + 1;
                } else {
                    xh->out_ep = c[i + 2];
                    xh->out_mps = mps;
                    xh->out_interval = c[i + 6];
                    xh->out_dci = 2 * (xh->out_ep & 0xF);
                }
            }
            if (boot && (c[i + 3] & 3) == 3 && (c[i + 2] & 0x80) && d->nhid < MAX_HIDS) {
                struct hid *h = hid_new(d);
                h->kind = boot;
                h->pad = -1;
                h->rdesc_len = rdesc;
                h->iface = iface;
                h->ep = c[i + 2];
                h->mps = (uint16_t)((c[i + 4] | c[i + 5] << 8) & 0x7FF);
                h->interval = c[i + 6];
                h->dci = 2 * (h->ep & 0xF) + 1;
                boot = 0;                       /* one endpoint per interface */
            }
            static const char *const kinds[] = { "control", "isochronous", "bulk", "interrupt" };
            rat_printf("xhcid:     endpoint %02x: %s %s, %u bytes, interval %u\n", c[i + 2],
                       kinds[c[i + 3] & 3], c[i + 2] & 0x80 ? "IN" : "OUT",
                       (c[i + 4] | c[i + 5] << 8) & 0x7FF, c[i + 6]);
        }
    }
    d->stor = d->bin.ep && d->bout.ep;
    /* an Xbox pad needs both its endpoints */
    for (int k = 0; k < d->nhid; k++)
        if (d->hid[k].kind == 4 && (!d->hid[k].ep || !d->hid[k].out_ep)) {
            struct hid t = d->hid[k];
            d->hid[k] = d->hid[d->nhid - 1];
            d->hid[--d->nhid] = t;
            k--;
        }
}

/* Reset a root port (USB 2; a USB 3 port enables itself); 0 when enabled. */
static int port_reset(uint32_t port)
{
    uint32_t sc = rd(op, OP_PORTSC(port));
    if (port_major[port] == 3) {
        if (sc & PORT_PED)
            return 0;
        wr(op, OP_PORTSC(port), (sc & PORT_KEEP) | PORT_WPR);
    } else {
        wr(op, OP_PORTSC(port), (sc & PORT_KEEP) | PORT_PR);
    }
    for (int t = 0; !((sc = rd(op, OP_PORTSC(port))) & PORT_PRC); t++) {
        if (t == 50)
            return -1;
        idle(10);
    }
    wr(op, OP_PORTSC(port), (sc & PORT_KEEP) | PORT_CHANGES);     /* clear them all */
    idle(10);                           /* reset recovery */
    return (rd(op, OP_PORTSC(port)) & PORT_PED) ? 0 : -1;
}

/* The xHCI endpoint interval: 2^interval x 125 us. A full- or low-speed
   device gives bInterval in ms, a faster one as 2^(bInterval-1) x 125 us. */
static uint32_t ep_interval(int speed, uint8_t b)
{
    if (speed >= 3)
        return b ? (b > 16 ? 15u : b - 1u) : 0u;
    uint32_t frames = b ? b * 8u : 8u, e = 0;
    while ((2u << e) <= frames)
        e++;
    return e < 3 ? 3 : e > 10 ? 10 : e;
}

/* Queue the next report transfer on a HID endpoint. */
static void hid_queue(struct dev *d, struct hid *h)
{
    ring_push(&h->ring, (uint32_t)h->buf.p, (uint32_t)(h->buf.p >> 32), h->mps,
              TRB_NORMAL << 10 | 1u << 5 | 1u << 2);    /* IOC, ISP */
    barrier();
    db[d->slot] = (uint32_t)h->dci;
}

static const char *hid_kind(const struct hid *h)
{
    return h->kind == 1 ? "keyboard" : h->kind == 2 ? "mouse" : h->kind == 3 ? "pad" : "Xbox controller";
}

/* A pad's name: its maker's and its own ("Microsoft Controller"), the
   maker left out when the name already starts with it. */
static const char *pad_name(struct dev *d)
{
    static char n[96];
    size_t ml = strlen(d->manu);
    if (!ml || (strlen(d->name) >= ml && !memcmp(d->name, d->manu, ml)))
        rat_snprintf(n, sizeof n, "%s", d->name[0] ? d->name : "pad");
    else
        rat_snprintf(n, sizeof n, "%s %s", d->manu, d->name);
    return n;
}

/* The HID interfaces that are not boot ones: those whose report
   descriptor describes a pad stay (pad.c), the others go. */
static void hid_pick_pads(struct dev *d)
{
    int keep = 0;
    for (int i = 0; i < d->nhid; i++) {
        struct hid *h = &d->hid[i];
        if (h->kind == 3) {
            int len = h->rdesc_len && h->rdesc_len <= PAGE ? h->rdesc_len : 0;
            if (!len || (len = control(d, 0x81, 6, 0x2200, h->iface, (uint16_t)len)) <= 0 ||
                (h->pad = pad_attach(d->where, pad_name(d), d->vendor, d->product,
                                    d->buf.v, len)) < 0)
                continue;                       /* not a pad: left alone */
        }
        if (h->kind == 4 && (h->pad = xbox_attach(h->xbox, d->where, pad_name(d), d->vendor, d->product)) < 0)
            continue;
        if (keep != i) {                        /* move it down, keeping both pages */
            struct hid t = d->hid[keep];
            d->hid[keep] = *h;
            *h = t;
        }
        keep++;
    }
    d->nhid = keep;
}

/* A packet to an Xbox pad, on its interrupt OUT endpoint. */
static void hid_send(struct dev *d, struct hid *h, const uint8_t *pkt, int len)
{
    if (len > 64 || len > h->out_mps)
        return;
    uint8_t *b = (uint8_t *)h->out_buf.v + h->out_next * 64;
    uint64_t p = h->out_buf.p + (uint64_t)h->out_next * 64;
    h->out_next = (h->out_next + 1) % (PAGE / 64);
    memcpy(b, pkt, (size_t)len);
    ring_push(&h->out_ring, (uint32_t)p, (uint32_t)(p >> 32), (uint32_t)len,
              TRB_NORMAL << 10 | 1u << 5);      /* IOC */
    barrier();
    db[d->slot] = (uint32_t)h->out_dci;
}

/* The HID endpoints could not be set up: none of them is used. */
static void hid_drop(struct dev *d)
{
    for (int i = 0; i < d->nhid; i++) {
        if (d->hid[i].kind == 3)
            pad_detach(d->hid[i].pad);
        if (d->hid[i].kind == 4)
            xbox_detach(d->hid[i].pad);
    }
    d->nhid = 0;
}

/* Boot protocol, idle, the endpoints, the first transfers. */
static void hid_start(struct dev *d)
{
    uint32_t add = 1, last = 1;
    hid_pick_pads(d);
    if (!d->nhid)
        return;
    for (int i = 0; i < d->nhid; i++) {
        struct hid *h = &d->hid[i];
        if (h->kind < 3)
            control(d, 0x21, 0x0B, 0, h->iface, 0);     /* SET_PROTOCOL: boot */
        if (h->kind < 4)
            control(d, 0x21, 0x0A, 0, h->iface, 0);     /* SET_IDLE: changes only (may stall) */
        if (h->kind == 4) {                             /* and the OUT endpoint */
            if (ring_init(&h->out_ring) < 0 || page_get(&h->out_buf) < 0) {
                print("xhcid: dma_alloc failed\n");
                hid_drop(d);
                return;
            }
            volatile uint32_t *ep = ctx(&d->in_ctx, h->out_dci + 1);
            for (int k = 0; k < 8; k++)
                ep[k] = 0;
            ep[0] = ep_interval(d->speed, h->out_interval) << 16;
            ep[1] = 3u << 1 | 3u << 3 | (uint32_t)h->out_mps << 16;   /* interrupt OUT */
            ep[2] = (uint32_t)h->out_ring.phys | 1;
            ep[3] = (uint32_t)(h->out_ring.phys >> 32);
            ep[4] = h->out_mps | (uint32_t)h->out_mps << 16;
            add |= 1u << h->out_dci;
            if ((uint32_t)h->out_dci > last)
                last = (uint32_t)h->out_dci;
            h->out_next = 0;
        }
        if (ring_init(&h->ring) < 0 || page_get(&h->buf) < 0) {
            print("xhcid: dma_alloc failed\n");
            hid_drop(d);
            return;
        }
        volatile uint32_t *ep = ctx(&d->in_ctx, h->dci + 1);
        for (int k = 0; k < 8; k++)
            ep[k] = 0;
        ep[0] = ep_interval(d->speed, h->interval) << 16;
        ep[1] = 3u << 1 | 7u << 3 | (uint32_t)h->mps << 16;   /* 3 retries, interrupt IN */
        ep[2] = (uint32_t)h->ring.phys | 1;
        ep[3] = (uint32_t)(h->ring.phys >> 32);
        ep[4] = h->mps | (uint32_t)h->mps << 16;              /* average TRB, max ESIT payload */
        add |= 1u << h->dci;
        if ((uint32_t)h->dci > last)
            last = (uint32_t)h->dci;
    }
    ctx(&d->in_ctx, 0)[0] = 0;
    ctx(&d->in_ctx, 0)[1] = add;
    volatile uint32_t *sl = ctx(&d->in_ctx, 1);
    sl[0] = (sl[0] & ~(0x1Fu << 27)) | last << 27;      /* context entries */
    barrier();
    int cc = command((uint32_t)d->in_ctx.p, (uint32_t)(d->in_ctx.p >> 32), 0,
                     TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, NULL);
    if (cc != CC_SUCCESS) {
        rat_printf("xhcid: %s: Configure Endpoint failed (code %d)\n", d->where, cc);
        hid_drop(d);
        return;
    }
    for (int i = 0; i < d->nhid; i++) {
        struct hid *h = &d->hid[i];
        hid_queue(d, h);
        if (h->kind == 4) {                     /* wake it: power on, its light */
            uint8_t pkt[64];
            int n;
            for (int k = 0; (n = xbox_init_packet(h->pad, k, pkt)) > 0; k++)
                hid_send(d, h, pkt, n);
        }
        rat_printf("xhcid: %s: %s ready\n", d->where, hid_kind(h));
    }
}

/* A report came (or a transfer failed) on a HID endpoint. */
static void hid_event(const struct event *e)
{
    for (int i = 0; i < MAX_DEVS; i++) {
        struct dev *d = &devs[i];
        if (!d->used || d->slot != ev_slot(e))
            continue;
        if (usbsnd_event(i, ev_dci(e), e->param, ev_code(e), e->status & 0xFFFFFF))
            return;
        if (midi_event(i, ev_dci(e), ev_code(e), e->status & 0xFFFFFF))
            return;
        for (int j = 0; j < d->nhid; j++) {
            struct hid *h = &d->hid[j];
            if (h->kind == 4 && h->out_dci == ev_dci(e)) {     /* a packet to an Xbox pad went */
                int cc = ev_code(e);
                if (cc != CC_SUCCESS && cc != CC_SHORT)
                    rat_printf("xhcid: %s: a packet to the Xbox controller failed (code %d)\n",
                               d->where, cc);
                if (cc != CC_SUCCESS && cc != CC_SHORT)
                    h->out_halted = 1;          /* reset from the main loop */
                return;
            }
            if (h->dci != ev_dci(e) || h->broken)
                continue;
            int cc = ev_code(e);
            if (cc != CC_SUCCESS && cc != CC_SHORT) {
                /* A stall or an error halts the endpoint: it is reset from
                   the main loop (we may be inside a command's wait here),
                   three times in a row at most. */
                if (++h->failures >= 3) {
                    rat_printf("xhcid: %s: %s transfer failed (code %d); stopped\n", d->where,
                               hid_kind(h), cc);
                    h->broken = 1;
                    if (h->kind == 1) {         /* no key stays held */
                        static const uint8_t nothing[8];
                        hid_keyboard(&h->kbd, nothing, 8);
                    }
                    d->replug = 1;              /* as if unplugged and plugged in */
                } else {
                    rat_printf("xhcid: %s: %s transfer failed (code %d); resetting it\n",
                               d->where, hid_kind(h), cc);
                    h->halted = 1;
                }
                return;
            }
            h->failures = 0;
            int len = h->mps - (int)(e->status & 0xFFFFFF);
            if (h->kind == 1) {
                if (hid_keyboard(&h->kbd, h->buf.v, len)) {
                    h->leds ^= 0x02;            /* Caps Lock's LED */
                    h->leds_pending = 1;        /* set from the main loop */
                }
            } else if (h->kind == 2) {
                hid_mouse(h->buf.v, len);
            } else if (h->kind == 3) {
                pad_report(h->pad, h->buf.v, len);
            } else {
                uint8_t reply[64];
                int n = xbox_report(h->pad, h->buf.v, len, reply);
                if (n > 0)
                    hid_send(d, h, reply, n);
            }
            hid_queue(d, h);
            return;
        }
    }
}

/* A message: inputd asks a pad to rumble (rat/pad.h). Only inputd may. */
static void pad_message(const struct rat_message *msg)
{
    uint64_t input = padfeed_input_pid();
    if (msg->type != PAD_MSG_RUMBLE || !input || msg->sender != input)
        return;
    const struct pad_rumble_msg *r = (const struct pad_rumble_msg *)msg->data;
    uint32_t kind = r->driver_slot & ~0xFFu;
    int slot = (int)(r->driver_slot & 0xFF);
    for (int i = 0; i < MAX_DEVS; i++)
        for (int j = 0; devs[i].used && j < devs[i].nhid; j++) {
            struct hid *h = &devs[i].hid[j];
            if (kind == PADFEED_HID && h->kind == 3 && h->pad == slot && !h->broken) {
                /* SET_REPORT, Output, its id: the report from pad.c */
                uint8_t *b = devs[i].buf.v;
                int n = pad_rumble(slot, r->strong, r->weak, b, PAGE);
                if (n > 0)
                    control(&devs[i], 0x21, 0x09, (uint16_t)(0x0200 | b[0]), h->iface,
                            (uint16_t)n);
                return;
            }
            if (kind == PADFEED_XBOX && h->kind == 4 && h->pad == slot && !h->broken) {
                uint8_t pkt[64];
                int n = xbox_rumble(slot, r->strong, r->weak, pkt);
                if (n > 0)
                    hid_send(&devs[i], h, pkt, n);
                return;
            }
        }
}

/* A device on a root port whose HID endpoint gave up: what a replug does
   (an Xbox controller handed to a virtual machine as it boots may fail
   so, and then works once plugged in again) -- removed, its port reset,
   set up again. Twice per port at most, so a device that keeps failing
   does not keep us busy. */
static void hid_replug(void)
{
    static uint8_t replugs[256];
    for (int i = 0; i < MAX_DEVS; i++) {
        struct dev *d = &devs[i];
        if (!d->used || !d->replug)
            continue;
        d->replug = 0;
        int p = d->root_port;
        if (d->parent >= 0 || p <= 0 || p > 255 || replugs[p] >= 2)
            continue;
        replugs[p]++;
        rat_printf("xhcid: %s: setting it up again\n", d->where);
        remove_device(i);
        idle(100);
        uint32_t sc = rd(op, OP_PORTSC((uint32_t)p));
        if (!(sc & PORT_CCS) || port_reset((uint32_t)p) < 0)
            continue;
        setup_device(-1, 0, p, 0, 0, (int)(rd(op, OP_PORTSC((uint32_t)p)) >> 10) & 0xF);
    }
}

/* Keyboard LEDs: SET_REPORT (output report 0, one byte). And endpoints
   that halted: reset (the controller's side and the device's), then a
   transfer again. */
static void hid_leds(void)
{
    for (int i = 0; i < MAX_DEVS; i++)
        for (int j = 0; devs[i].used && j < devs[i].nhid; j++) {
            struct hid *h = &devs[i].hid[j];
            if (h->halted && !h->broken) {
                h->halted = 0;
                ep_recover(&devs[i], h->dci, &h->ring, 1);
                control(&devs[i], 0x02, 1, 0, h->ep, 0);    /* CLEAR_FEATURE(ENDPOINT_HALT) */
                hid_queue(&devs[i], h);
            }
            if (h->out_halted && !h->broken) {
                h->out_halted = 0;
                ep_recover(&devs[i], h->out_dci, &h->out_ring, 1);
                control(&devs[i], 0x02, 1, 0, h->out_ep, 0);
            }
            if (!h->leds_pending)
                continue;
            h->leds_pending = 0;
            ((uint8_t *)devs[i].buf.v)[0] = h->leds;
            control(&devs[i], 0x21, 0x09, 0x0200, h->iface, 1);
        }
}

/* ---- storage: bulk endpoints (the SCSI side is stor.c) ---- */

/* Give the bulk endpoints their contexts (fresh rings) and tell the
   controller: Configure Endpoint, adding them -- and first dropping them
   when `again` (a reset: the controller forgets their state, the data
   toggle too, as the device has). 0 or -1. */
static int bulk_configure(struct dev *d, int again)
{
    uint32_t add = 1, drop = 0;
    uint32_t last = ctx(&d->in_ctx, 1)[0] >> 27;
    struct bulk *eps[2] = { &d->bout, &d->bin };
    for (int k = 0; k < 2; k++) {
        struct bulk *b = eps[k];
        if (ring_init(&b->ring) < 0)
            return -1;
        volatile uint32_t *ep = ctx(&d->in_ctx, b->dci + 1);
        for (int j = 0; j < 8; j++)
            ep[j] = 0;
        uint32_t type = b->ep & 0x80 ? 6 : 2;           /* bulk IN, bulk OUT */
        ep[1] = 3u << 1 | type << 3 | (uint32_t)b->burst << 8 | (uint32_t)b->mps << 16;
        ep[2] = (uint32_t)b->ring.phys | 1;
        ep[3] = (uint32_t)(b->ring.phys >> 32);
        ep[4] = 3072;                                   /* average TRB length */
        add |= 1u << b->dci;
        if (again)
            drop |= 1u << b->dci;
        if ((uint32_t)b->dci > last)
            last = (uint32_t)b->dci;
    }
    ctx(&d->in_ctx, 0)[0] = drop;
    ctx(&d->in_ctx, 0)[1] = add;
    volatile uint32_t *sl = ctx(&d->in_ctx, 1);
    sl[0] = (sl[0] & ~(0x1Fu << 27)) | last << 27;
    barrier();
    int cc = command((uint32_t)d->in_ctx.p, (uint32_t)(d->in_ctx.p >> 32), 0,
                     TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, NULL);
    if (cc != CC_SUCCESS) {
        rat_printf("xhcid: %s: Configure Endpoint (storage) failed (code %d)\n", d->where, cc);
        return -1;
    }
    return 0;
}

int xhc_bulk(int dev, int in, uint64_t phys, uint32_t len, uint32_t *moved, uint32_t ms)
{
    struct dev *d = &devs[dev];
    struct bulk *b = in ? &d->bin : &d->bout;
    *moved = 0;
    if (!d->used || !d->stor)
        return -3;
    /* One TD: a normal TRB per page (a TRB's buffer must not cross a
       64 KiB boundary; a page never does), chained (CH), each with ISP so
       a short packet ends the TD with an event; the last with IOC. TD
       Size: the packets still to come after this TRB, at most 31. */
    uint64_t at[8];
    uint32_t off[8], n = 0, done = 0;
    while (done < len && n < 8) {
        uint64_t p = phys + done;
        uint32_t chunk = PAGE - (uint32_t)(p & (PAGE - 1));
        if (chunk > len - done)
            chunk = len - done;
        uint32_t after = len - done - chunk;
        uint32_t tds = (after + b->mps - 1) / b->mps;
        int end = done + chunk == len;
        off[n] = done;
        at[n++] = ring_push(&b->ring, (uint32_t)p, (uint32_t)(p >> 32),
                            chunk | (tds > 31 ? 31u : tds) << 17,
                            TRB_NORMAL << 10 | 1u << 2 | (end ? 1u << 5 : 1u << 4));
        done += chunk;
    }
    if (done < len)
        return -2;                      /* longer than the buffers we use */
    barrier();
    db[d->slot] = (uint32_t)b->dci;
    struct event e;
    struct wanted w = { .slot = d->slot, .dci = b->dci, .trb = at, .n = (int)n,
                        .root_port = d->root_port };
    if (wait_event(&w, &e, ms) < 0) {
        rat_printf("xhcid: %s: storage transfer timed out, or was cut off\n", d->where);
        ep_recover(d, b->dci, &b->ring, 0);
        return -2;
    }
    /* Where it ended: the TRB the event names, less what it did not move. */
    uint32_t end = len;
    for (uint32_t k = 0; k < n; k++)
        if (at[k] == e.param)
            end = off[k] + (k + 1 < n ? off[k + 1] - off[k] : len - off[k]);
    uint32_t residue = e.status & 0xFFFFFF;
    *moved = residue <= end ? end - residue : 0;
    int cc = ev_code(&e);
    if (cc == CC_SUCCESS || cc == CC_SHORT)
        return 0;
    ep_recover(d, b->dci, &b->ring, 1);
    control(d, 0x02, 1, 0, b->ep, 0);   /* CLEAR_FEATURE(ENDPOINT_HALT) */
    if (cc == CC_STALL)
        return -1;
    rat_printf("xhcid: %s: storage transfer failed (code %d)\n", d->where, cc);
    return -2;
}

int xhc_bot_reset(int dev)
{
    struct dev *d = &devs[dev];
    if (!d->used || !d->stor)
        return -1;
    /* Bulk-Only Mass Storage Reset, then both endpoints' halts cleared on
       the device; the controller's side starts over too. */
    control(d, 0x21, 0xFF, 0, d->stor_iface, 0);
    control(d, 0x02, 1, 0, d->bin.ep, 0);
    control(d, 0x02, 1, 0, d->bout.ep, 0);
    return bulk_configure(d, 1);
}

int xhc_max_lun(int dev)
{
    struct dev *d = &devs[dev];
    /* GET MAX LUN; a device with one unit may stall it. */
    if (control(d, 0xA1, 0xFE, 0, d->stor_iface, 1) < 1)
        return 0;
    uint8_t m = ((const uint8_t *)d->buf.v)[0];
    return m > 15 ? 0 : m;
}

const char *xhc_where(int dev)
{
    return devs[dev].where;
}

int xhc_subclass(int dev)
{
    return devs[dev].stor_sub;
}

/* ---- bulk and interrupt endpoints for midi.c ---- */

const char *xhc_name(int dev)
{
    return pad_name(&devs[dev]);
}

static int pipe_dci(const struct pipe *p) { return 2 * (p->ep & 15) + (p->ep >> 7); }

int xhc_pipe_open(int dev, struct pipe *const *pipes, int n)
{
    struct dev *d = &devs[dev];
    uint32_t add = 1, last = ctx(&d->in_ctx, 1)[0] >> 27;
    for (int i = 0; i < n; i++) {
        struct pipe *p = pipes[i];
        const int dci = pipe_dci(p), interrupt = p->type == 3;
        if (ring_init(&p->ring) < 0 || page_get(&p->buf) < 0) {
            print("xhcid: dma_alloc failed\n");
            return -1;
        }
        volatile uint32_t *ep = ctx(&d->in_ctx, dci + 1);
        for (int k = 0; k < 8; k++)
            ep[k] = 0;
        ep[0] = interrupt ? ep_interval(d->speed, p->interval) << 16 : 0;
        ep[1] = 3u << 1 | (uint32_t)(p->type + (p->ep & 0x80 ? 4 : 0)) << 3 | (uint32_t)p->mps << 16;
        ep[2] = (uint32_t)p->ring.phys | 1;
        ep[3] = (uint32_t)(p->ring.phys >> 32);
        ep[4] = p->mps | (interrupt ? (uint32_t)p->mps << 16 : 0);     /* average TRB, max ESIT payload */
        add |= 1u << dci;
        if ((uint32_t)dci > last)
            last = (uint32_t)dci;
    }
    ctx(&d->in_ctx, 0)[0] = 0;
    ctx(&d->in_ctx, 0)[1] = add;
    volatile uint32_t *sl = ctx(&d->in_ctx, 1);
    sl[0] = (sl[0] & ~(0x1Fu << 27)) | last << 27;      /* context entries */
    barrier();
    int cc = command((uint32_t)d->in_ctx.p, (uint32_t)(d->in_ctx.p >> 32), 0,
                     TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, NULL);
    if (cc == CC_SUCCESS)
        return 0;
    rat_printf("xhcid: %s: Configure Endpoint (MIDI) failed (code %d)\n", d->where, cc);
    return -1;
}

void xhc_pipe_queue(int dev, struct pipe *p, uint32_t at, uint32_t len)
{
    uint64_t phys = p->buf.p + at;
    ring_push(&p->ring, (uint32_t)phys, (uint32_t)(phys >> 32), len,
              TRB_NORMAL << 10 | 1u << 5 | 1u << 2);    /* IOC, ISP */
    barrier();
    db[devs[dev].slot] = (uint32_t)pipe_dci(p);
}

void xhc_pipe_reset(int dev, struct pipe *p)
{
    ep_recover(&devs[dev], pipe_dci(p), &p->ring, 1);
    control(&devs[dev], 0x02, 1, 0, p->ep, 0);          /* CLEAR_FEATURE(ENDPOINT_HALT) */
}

/* ---- control and isochronous transfers for sound.c ---- */

int xhc_interrupts(void) { return interrupts; }
int xhc_speed(int dev) { return devs[dev].speed; }

int xhc_control(int dev, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                void *data, uint16_t length)
{
    struct dev *d = &devs[dev];
    if (!d->used || length > PAGE)
        return -1;
    if (length && !(type & 0x80))
        memcpy(d->buf.v, data, length);
    int n = control(d, type, request, value, index, length);
    if (n > 0 && (type & 0x80))
        memcpy(data, d->buf.v, (size_t)n);
    return n;
}

static int iso_dci(const struct iso *iso) { return 2 * (iso->ep & 15) + (iso->ep >> 7); }

/* Configure Endpoint: take this one out, put it in (afresh), or both. */
static int iso_configure(struct dev *d, const struct iso *iso, int out, int in)
{
    uint32_t bit = 1u << iso_dci(iso), last = ctx(&d->in_ctx, 1)[0] >> 27;
    ctx(&d->in_ctx, 0)[0] = out ? bit : 0;
    ctx(&d->in_ctx, 0)[1] = 1 | (in ? bit : 0);
    if (in && (uint32_t)iso_dci(iso) > last) {
        volatile uint32_t *sl = ctx(&d->in_ctx, 1);
        sl[0] = (sl[0] & ~(0x1Fu << 27)) | (uint32_t)iso_dci(iso) << 27;
    }
    barrier();
    return command((uint32_t)d->in_ctx.p, (uint32_t)(d->in_ctx.p >> 32), 0,
                   TRB_CONFIG_EP << 10 | (uint32_t)d->slot << 24, NULL);
}

int xhc_iso_open(int dev, struct iso *iso, uint32_t bytes, uint32_t slots)
{
    struct dev *d = &devs[dev];
    int again = iso->open;
    iso->open = 0;                      /* what is still on its way is not looked at */
    if (!d->used || !iso->mps || !(iso->ep & 15) || slots > ISO_RING / 2)
        return -1;
    iso->slots = slots;
    iso->stride = 64;                   /* a power of two: no slot crosses 64 KiB */
    while (iso->stride < bytes)
        iso->stride <<= 1;
    /* In pieces of 64 KiB, the most one allocation gives (a fast sound card
       has 512 slots); the first is smaller where less will do. (What is
       there stays for the next one.) */
    uint64_t need = (uint64_t)iso->stride * slots;
    uint32_t piece = need < ISO_PIECE ? (uint32_t)need : ISO_PIECE;
    if (iso->pieces && iso->piece < piece)
        iso->pieces = 0;
    if (!iso->pieces)
        iso->piece = piece;
    while ((uint64_t)iso->pieces * iso->piece < need) {
        struct rat_dma m;
        if (iso->pieces == ISO_PIECES || sys_dma_alloc(iso->piece, &m) < 0) {
            print("xhcid: dma_alloc failed\n");
            return -1;
        }
        iso->buf[iso->pieces] = (uint8_t *)m.vaddr;
        iso->buf_phys[iso->pieces++] = m.paddr;
    }
    iso->ring.size = ISO_RING;
    if (ring_init(&iso->ring) < 0)
        return -1;
    iso->queued = iso->done = 0;

    uint32_t payload = (uint32_t)iso->mps * (iso->mult + 1u), b = iso->interval;
    b = (b ? b - 1 : 0) + (d->speed >= 3 ? 0 : 3);      /* 2^b x 125 us */
    volatile uint32_t *ep = ctx(&d->in_ctx, iso_dci(iso) + 1);
    for (int k = 0; k < 8; k++)
        ep[k] = 0;
    ep[0] = (b > 15 ? 15 : b) << 16;
    ep[1] = (iso->ep & 0x80 ? 5u : 1u) << 3 | (uint32_t)iso->mult << 8 |    /* no retries */
            (uint32_t)iso->mps << 16;
    ep[2] = (uint32_t)iso->ring.phys | 1;
    ep[3] = (uint32_t)(iso->ring.phys >> 32);
    ep[4] = payload | payload << 16;                    /* average TRB, max ESIT payload */
    int cc = iso_configure(d, iso, again, 1);
    if (cc != CC_SUCCESS) {
        rat_printf("xhcid: %s: Configure Endpoint (sound) failed (code %d)\n", d->where, cc);
        return -1;
    }
    iso->open = 1;
    return 0;
}

void xhc_iso_close(int dev, struct iso *iso)
{
    if (!iso->open)
        return;
    iso->open = 0;
    if (devs[dev].used)
        iso_configure(&devs[dev], iso, 1, 0);
}

uint8_t *xhc_iso_slot(const struct iso *iso, uint32_t slot)
{
    uint32_t at = slot * iso->stride;
    return iso->buf[at / iso->piece] + at % iso->piece;
}

uint8_t *xhc_iso_next(struct iso *iso)
{
    return xhc_iso_slot(iso, iso->queued & (iso->slots - 1));
}

/* One Isoch TD of one TRB, for the next interval that is free (SIA). A
   received packet always makes an event, for its length; whether it is worth
   an interrupt (BEI: not) is `last`'s to say. */
void xhc_iso_queue(struct iso *iso, uint32_t bytes, int last)
{
    uint32_t slot = iso->queued & (iso->slots - 1);
    uint32_t at = slot * iso->stride;
    uint64_t p = iso->buf_phys[at / iso->piece] + at % iso->piece;
    uint32_t parts = bytes ? (bytes + iso->mps - 1) / iso->mps : 1, flags = 0;
    if (iso->ep & 0x80)
        flags = 1u << 5 | (last ? 0 : 1u << 9);
    else if (last)
        flags = 1u << 5;
    iso->nth[iso->ring.idx] = iso->queued;
    iso->len[slot] = (uint16_t)bytes;
    ring_push(&iso->ring, (uint32_t)p, (uint32_t)(p >> 32), bytes,
              1u << 31 | (parts - 1) << 16 | TRB_ISOCH << 10 | flags);
    iso->queued++;
}

void xhc_iso_go(int dev, struct iso *iso)
{
    barrier();
    db[devs[dev].slot] = (uint32_t)iso_dci(iso);
}

/* ---- devices coming and going ---- */

/* "port 5", then ".n" for each hub port on the way. */
static void name_place(struct dev *d)
{
    char *w = d->where;
    int k = 0;
    const char *p = "port ";
    while (*p)
        w[k++] = *p++;
    uint32_t v = (uint32_t)d->root_port;
    for (int tier = -1; tier < d->depth; tier++) {
        if (tier >= 0) {
            w[k++] = '.';
            v = d->route >> (4 * tier) & 0xF;
        }
        if (v >= 100)
            w[k++] = (char)('0' + v / 100);
        if (v >= 10)
            w[k++] = (char)('0' + v / 10 % 10);
        w[k++] = (char)('0' + v % 10);
    }
    w[k] = '\0';
}

static void hub_start(int i);

/* A device has just been enabled on a port (a root port, or port pport of
   hub parent): give it a slot and an address, read what it is, configure
   it, start its driver (HID, hub). 0, or -1 (nothing kept). */
static int setup_device(int parent, int pport, int root_port, uint32_t route, int depth, int speed)
{
    int i = 0;
    while (i < MAX_DEVS && devs[i].used)
        i++;
    if (i == MAX_DEVS) {
        print("xhcid: too many devices\n");
        return -1;
    }
    struct dev *d = &devs[i];
    d->parent = parent;
    d->parent_port = pport;
    d->root_port = root_port;
    d->route = route;
    d->depth = depth;
    d->speed = speed;
    d->nhid = 0;
    d->hub_ports = 0;
    d->hub_seen = 0;
    memset(d->hub_fails, 0, sizeof d->hub_fails);
    d->sound = 0;
    d->replug = 0;
    d->new_stor = 0;
    d->tt_slot = d->tt_port = 0;
    if (parent >= 0 && speed <= 2) {
        const struct dev *h = &devs[parent];    /* a full-speed hub has the same one */
        d->tt_slot = h->speed == 3 ? h->slot : h->tt_slot;
        d->tt_port = h->speed == 3 ? pport : h->tt_port;
    }
    d->name[0] = '\0';
    name_place(d);

    int slot = 0;
    if (command(0, 0, 0, TRB_ENABLE_SLOT << 10, &slot) != CC_SUCCESS || slot <= 0) {
        rat_printf("xhcid: %s: Enable Slot failed\n", d->where);
        return -1;
    }
    d->slot = slot;
    if (page_get(&d->in_ctx) < 0 || page_get(&d->dev_ctx) < 0 || page_get(&d->buf) < 0 ||
        ring_init(&d->ep0) < 0) {
        print("xhcid: dma_alloc failed\n");
        goto drop;
    }
    dcbaa[slot] = d->dev_ctx.p;

    /* The input context: add the slot (A0) and endpoint 0 (A1). A low- or
       full-speed device behind a high-speed hub talks through that hub's
       transaction translator (TT), also with full-speed hubs in between:
       its slot names the hub and the port there. */
    d->mps0 = d->speed >= 4 ? 512 : d->speed == 3 ? 64 : 8;
    ctx(&d->in_ctx, 0)[1] = 0x3;
    volatile uint32_t *sl = ctx(&d->in_ctx, 1);
    sl[0] = route | (uint32_t)d->speed << 20 | 1u << 27;     /* context entries: 1 */
    sl[1] = (uint32_t)root_port << 16;
    sl[2] = (uint32_t)d->tt_slot | (uint32_t)d->tt_port << 8;
    volatile uint32_t *e0 = ctx(&d->in_ctx, 2);
    e0[1] = 3u << 1 | 4u << 3 | d->mps0 << 16;          /* 3 retries, control, max packet */
    e0[2] = (uint32_t)d->ep0.phys | 1;                  /* dequeue cycle state 1 */
    e0[3] = (uint32_t)(d->ep0.phys >> 32);
    e0[4] = 8;                                          /* average TRB length */
    barrier();
    d->used = 1;            /* from here its events are ours */
    int cc = command((uint32_t)d->in_ctx.p, (uint32_t)(d->in_ctx.p >> 32), 0,
                     TRB_ADDRESS_DEV << 10 | (uint32_t)slot << 24, NULL);
    if (cc != CC_SUCCESS) {
        rat_printf("xhcid: %s: Address Device failed (code %d)\n", d->where, cc);
        goto drop;
    }
    idle(10);                   /* it has 2 ms to take its address (USB 2.0, 9.2.6.3) */

    /* The first 8 bytes of the device descriptor hold endpoint 0's real
       max packet size: a full-speed device may have 8, 16, 32 or 64. */
    const uint8_t *b = d->buf.v;
    if (get_descriptor(d, 1, 0, 0, 8) < 8) {
        rat_printf("xhcid: %s: no device descriptor\n", d->where);
        goto drop;
    }
    uint32_t mps = d->speed >= 4 ? 1u << b[7] : b[7];
    if (mps && mps != d->mps0) {
        d->mps0 = mps;
        ctx(&d->in_ctx, 0)[0] = 0;
        ctx(&d->in_ctx, 0)[1] = 0x2;                    /* evaluate endpoint 0 */
        e0[1] = (e0[1] & 0xFFFF) | mps << 16;
        barrier();
        command((uint32_t)d->in_ctx.p, (uint32_t)(d->in_ctx.p >> 32), 0,
                TRB_EVAL_CTX << 10 | (uint32_t)slot << 24, NULL);
    }
    if (get_descriptor(d, 1, 0, 0, 18) < 18) {
        rat_printf("xhcid: %s: no device descriptor\n", d->where);
        goto drop;
    }
    uint16_t vendor = (uint16_t)(b[8] | b[9] << 8), product = (uint16_t)(b[10] | b[11] << 8);
    uint16_t usb = (uint16_t)(b[2] | b[3] << 8);
    uint8_t dclass = b[4], imanu = b[14], iprod = b[15];
    char *manu = d->manu;
    d->vendor = vendor;
    d->product = product;
    get_string(d, imanu, d->manu, sizeof d->manu);
    get_string(d, iprod, d->name, sizeof d->name);
    rat_printf("xhcid: %s (slot %d): %04x:%04x '%s%s%s', USB %x.%x, %s\n", d->where, slot,
               vendor, product, manu, manu[0] && d->name[0] ? " " : "", d->name, usb >> 8,
               (usb >> 4) & 0xF, speed_name(d->speed));

    /* Configuration 1: all of it, then select it. */
    if (get_descriptor(d, 2, 0, 0, 9) < 9) {
        rat_printf("xhcid: %s: no configuration descriptor\n", d->where);
        goto drop;
    }
    uint16_t total = (uint16_t)(b[2] | b[3] << 8);
    if (total > PAGE)
        total = PAGE;
    int n = get_descriptor(d, 2, 0, 0, total);
    if (n < 9)
        goto drop;
    uint8_t value = b[5];
    log_config(d, n);
    int midi = midi_config(i, b, n);
    if (control(d, 0x00, 9, value, 0, 0) < 0) {
        rat_printf("xhcid: %s: SET_CONFIGURATION failed\n", d->where);
        goto drop;
    }
    if (d->nhid)
        hid_start(d);
    if (d->stor) {
        if (bulk_configure(d, 0) == 0)
            d->new_stor = 1;    /* its units from the main loop: they may take long */
        else
            d->stor = 0;
    }
    if (midi)
        midi_attach(i);
    if (dclass == 9)
        hub_start(i);
    return 0;

drop:
    midi_detach(i);
    d->used = 0;
    command(0, 0, 0, TRB_DISABLE_SLOT << 10 | (uint32_t)slot << 24, NULL);
    dcbaa[slot] = 0;
    return -1;
}

/* A device is gone (unplugged, or its hub is): what is behind it first,
   then its keys are let go (inputd must not think them held), then its
   slot is given back. */
static void remove_device(int i)
{
    struct dev *d = &devs[i];
    for (int j = 0; j < MAX_DEVS; j++)
        if (devs[j].used && devs[j].parent == i)
            remove_device(j);
    static const uint8_t nothing[8];
    for (int k = 0; k < d->nhid; k++) {
        if (d->hid[k].kind == 1)
            hid_keyboard(&d->hid[k].kbd, nothing, 8);
        if (d->hid[k].kind == 3)
            pad_detach(d->hid[k].pad);
        if (d->hid[k].kind == 4)
            xbox_detach(d->hid[k].pad);
    }
    if (d->stor)
        stor_detach(i);
    d->stor = 0;
    d->used = 0;
    usbsnd_detach(i);
    midi_detach(i);
    command(0, 0, 0, TRB_DISABLE_SLOT << 10 | (uint32_t)d->slot << 24, NULL);
    dcbaa[d->slot] = 0;
    if (d->parent >= 0)
        devs[d->parent].hub_seen &= ~(1u << d->parent_port);
    rat_printf("xhcid: %s: '%s' removed\n", d->where, d->name);
}

/* ---- hubs ---- */

/* Hub class requests (USB 2 chapter 11, USB 3 chapter 10). */
#define HUB_PORT_RESET     4
#define HUB_PORT_POWER     8
#define HUB_C_CONNECTION   16
#define HUB_C_RESET        20
#define HUB_SET_DEPTH      12

/* A port's status and change bits; -1 if the hub does not answer. */
static int hub_port_status(struct dev *h, int port, uint16_t *status, uint16_t *change)
{
    if (control(h, 0xA3, 0, 0, (uint16_t)port, 4) < 4)
        return -1;
    const uint8_t *b = h->buf.v;
    *status = (uint16_t)(b[0] | b[1] << 8);
    *change = (uint16_t)(b[2] | b[3] << 8);
    return 0;
}

static void hub_feature(struct dev *h, int set, int feature, int port)
{
    control(h, 0x23, set ? 3 : 1, (uint16_t)feature, (uint16_t)port, 0);
}

/* Look at every port of hub i: set up what came, remove what went. */
static void hub_poll(int i)
{
    for (int p = 1; devs[i].used && p <= devs[i].hub_ports; p++) {
        struct dev *h = &devs[i];
        uint16_t st, ch;
        if (hub_port_status(h, p, &st, &ch) < 0)
            return;
        /* Acknowledge every change: connection, enable, suspend,
           over-current, reset (USB 3: also warm reset, link state, config
           error -- bits 5-7, features 29, 25, 26). */
        static const uint8_t c_feature[8] = { 16, 17, 18, 19, 20, 29, 25, 26 };
        for (int b = 0; b < 8; b++)
            if (ch >> b & 1)
                hub_feature(h, 0, c_feature[b], p);
        if ((ch & 1) || !(st & 1))
            h->hub_fails[p] = 0;        /* another device, or none: a fresh start */
        int has = h->hub_seen >> p & 1;
        if (has && (!(st & 1) || (ch & 1))) {
            for (int j = 0; j < MAX_DEVS; j++)
                if (devs[j].used && devs[j].parent == i && devs[j].parent_port == p)
                    remove_device(j);
            has = 0;
        }
        if (!(st & 1) || has || h->depth + 1 > 5 || h->hub_fails[p] >= TRIES)
            continue;
        if (++h->hub_fails[p] == TRIES)
            rat_printf("xhcid: %s: hub port %d: the last try\n", h->where, p);

        /* A device came: reset the port, then it is enabled at its speed. */
        hub_feature(h, 1, HUB_PORT_RESET, p);
        int ok = 0;
        for (int t = 0; t < 50 && !ok; t++) {
            idle(10);
            if (hub_port_status(h, p, &st, &ch) < 0)
                return;
            ok = (ch & 0x10) != 0;
        }
        if (!ok) {
            rat_printf("xhcid: %s: hub port %d does not reset\n", h->where, p);
            continue;
        }
        hub_feature(h, 0, HUB_C_RESET, p);
        idle(10);                       /* reset recovery */
        if (h->speed < 4 && !(st & 2))
            continue;                   /* not enabled */
        int speed = h->speed >= 4 ? 4 : (st & 0x200) ? 2 : (st & 0x400) ? 3 : 1;
        if (setup_device(i, p, devs[i].root_port, devs[i].route | (uint32_t)p << (4 * devs[i].depth),
                         devs[i].depth + 1, speed) == 0) {
            devs[i].hub_seen |= 1u << p;
            devs[i].hub_fails[p] = 0;
        }
    }
}

/* A hub was configured: tell the controller it is one, power its ports,
   look at them. */
static void hub_start(int i)
{
    struct dev *h = &devs[i];
    int ss = h->speed >= 4;
    if (control(h, 0xA0, 6, ss ? 0x2A00 : 0x2900, 0, 12) < 7) {
        rat_printf("xhcid: %s: no hub descriptor\n", h->where);
        return;
    }
    const uint8_t *b = h->buf.v;
    int ports = b[2] > HUB_PORTS ? HUB_PORTS : b[2];
    uint32_t power_ms = b[5] * 2u;
    rat_printf("xhcid: %s: a hub with %u ports\n", h->where, b[2]);

    ctx(&h->in_ctx, 0)[0] = 0;
    ctx(&h->in_ctx, 0)[1] = 0x1;                        /* the slot only */
    volatile uint32_t *sl = ctx(&h->in_ctx, 1);
    sl[0] |= 1u << 26;                                  /* a hub */
    sl[1] = (sl[1] & 0x00FFFFFFu) | (uint32_t)ports << 24;
    barrier();
    int cc = command((uint32_t)h->in_ctx.p, (uint32_t)(h->in_ctx.p >> 32), 0,
                     TRB_CONFIG_EP << 10 | (uint32_t)h->slot << 24, NULL);
    if (cc != CC_SUCCESS)
        rat_printf("xhcid: %s: the controller did not take the hub (code %d)\n", h->where, cc);
    if (ss)
        control(h, 0x20, HUB_SET_DEPTH, (uint16_t)h->depth, 0, 0);
    for (int p = 1; p <= ports; p++)
        hub_feature(h, 1, HUB_PORT_POWER, p);
    idle(power_ms < 100 ? 100 : power_ms);
    h->hub_ports = ports;
    hub_poll(i);
}

/* ---- root ports ---- */

static uint8_t port_pending[256];
static uint8_t port_fails[256];         /* how often its device was not set up, in a row */

static void port_event(uint32_t port)
{
    if (port >= 1 && port <= max_ports)
        port_pending[port] = 1;         /* looked at from the main loop */
}

/* Root port p: acknowledge its changes; set up a device that came, remove
   one that went. */
static void root_port_check(uint32_t p)
{
    uint32_t sc = rd(op, OP_PORTSC(p));
    wr(op, OP_PORTSC(p), (sc & PORT_KEEP) | (sc & PORT_CHANGES));
    int here = -1;
    for (int j = 0; j < MAX_DEVS; j++)
        if (devs[j].used && devs[j].parent < 0 && devs[j].root_port == (int)p)
            here = j;
    if (!(sc & PORT_CCS) || (sc & PORT_CSC)) {      /* it went, or it is another one */
        port_fails[p] = 0;
        if (here >= 0)
            remove_device(here), here = -1;
    }
    /* Our own reset raises an event, and so brings us back here: a device
       that cannot be set up is not tried for ever. */
    if (here >= 0 || !(sc & PORT_CCS) || port_fails[p] >= TRIES)
        return;
    if (++port_fails[p] == TRIES)
        rat_printf("xhcid: port %u: the last try\n", p);
    if (port_reset(p) < 0) {
        rat_printf("xhcid: port %u: a device, but the port does not enable\n", p);
        return;
    }
    if (setup_device(-1, 0, (int)p, 0, 0, (int)(rd(op, OP_PORTSC(p)) >> 10) & 0xF) == 0)
        port_fails[p] = 0;
}

/* ---- bring-up ---- */

/* Extended capabilities: take the controller from the BIOS (USB Legacy
   Support), and learn which ports are USB 2 and which USB 3. */
static void ext_caps(uint32_t hcc)
{
    uint32_t off = (hcc >> 16) << 2;
    for (int guard = 0; off && guard < 64; guard++) {
        uint32_t v = rd(cap, off);
        uint8_t id = v & 0xFF;
        if (id == 1) {
            if (v & 1u << 16) {                         /* the BIOS owns it */
                wr(cap, off, v | 1u << 24);
                if (wait_reg(cap, off, 1u << 16, 0, 1000) < 0)
                    print("xhcid: the BIOS does not let go; taking it anyway\n");
            }
            wr(cap, off + 4, (rd(cap, off + 4) & 0xE0000000u) & ~0x1Fu);   /* no SMIs */
        } else if (id == 2) {
            uint8_t major = (uint8_t)(v >> 24);
            uint32_t ports = rd(cap, off + 8);
            uint32_t first = ports & 0xFF, count = (ports >> 8) & 0xFF;
            for (uint32_t p = first; p < first + count && p < 256; p++)
                port_major[p] = major;
        }
        uint32_t next = (v >> 8) & 0xFF;
        off = next ? off + (next << 2) : 0;
    }
}

static int bring_up(void)
{
    uint32_t hcs1 = rd(cap, CAP_HCSPARAMS1), hcs2 = rd(cap, CAP_HCSPARAMS2);
    uint32_t hcc = rd(cap, CAP_HCCPARAMS1);
    if (hcs1 == 0xFFFFFFFFu) {
        print("xhcid: the controller does not answer\n");
        return -1;
    }
    op = cap + (rd(cap, CAP_CAPLENGTH) & 0xFF);
    rt = cap + (rd(cap, CAP_RTSOFF) & ~0x1Fu);
    db = (volatile uint32_t *)(cap + (rd(cap, CAP_DBOFF) & ~0x3u));
    max_slots = hcs1 & 0xFF;
    max_ports = (hcs1 >> 24) & 0xFF;
    ctx_size = hcc & (1u << 2) ? 64 : 32;
    if (!(rd(op, OP_PAGESIZE) & 1)) {
        print("xhcid: the controller cannot use 4 KiB pages\n");
        return -1;
    }
    ext_caps(hcc);

    /* Stop, then reset. */
    if (!(rd(op, OP_USBSTS) & STS_HCH)) {
        wr(op, OP_USBCMD, rd(op, OP_USBCMD) & ~CMD_RS);
        if (wait_reg(op, OP_USBSTS, STS_HCH, STS_HCH, 100) < 0) {
            print("xhcid: the controller does not stop\n");
            return -1;
        }
    }
    wr(op, OP_USBCMD, CMD_HCRST);
    sys_sleep(1);               /* some controllers hang the bus if read at once */
    if (wait_reg(op, OP_USBCMD, CMD_HCRST, 0, 1000) < 0 ||
        wait_reg(op, OP_USBSTS, STS_CNR, 0, 1000) < 0) {
        print("xhcid: the controller does not reset\n");
        return -1;
    }

    uint32_t slots = max_slots < MAX_DEVS ? max_slots : MAX_DEVS;
    wr(op, OP_CONFIG, slots);

    /* The DCBAA, and the scratchpad the controller may ask for. */
    struct page pg;
    if (page_alloc(&pg) < 0)
        return -1;
    dcbaa = pg.v;
    uint32_t scratch = ((hcs2 >> 21) & 0x1F) << 5 | (hcs2 >> 27);
    if (scratch) {
        struct page arr;
        if (scratch > PAGE / 8 || page_alloc(&arr) < 0)
            return -1;
        for (uint32_t i = 0; i < scratch; i++) {
            struct page sp;
            if (page_alloc(&sp) < 0)
                return -1;
            ((volatile uint64_t *)arr.v)[i] = sp.p;
        }
        dcbaa[0] = arr.p;
    }
    wr64(op, OP_DCBAAP, pg.p);

    /* The command ring. */
    if (ring_init(&cmd_ring) < 0)
        return -1;
    wr64(op, OP_CRCR, cmd_ring.phys | 1);

    /* The event ring: one segment, in a segment table of one entry. */
    struct page er, erst;
    if (ring_alloc(EVENT_TRBS * 16, &er) < 0 || page_alloc(&erst) < 0)
        return -1;
    ev = er.v;
    ev_phys = er.p;
    volatile uint32_t *seg = erst.v;
    seg[0] = (uint32_t)er.p;
    seg[1] = (uint32_t)(er.p >> 32);
    seg[2] = EVENT_TRBS;
    wr(rt, RT_IR0 + IR_IMOD, 500);                      /* 125 us between two, at least */
    wr(rt, RT_IR0 + IR_IMAN, irq ? 3 : 1);              /* enable; clear what was pending */
    wr(rt, RT_IR0 + IR_ERSTSZ, 1);
    wr64(rt, RT_IR0 + IR_ERDP, er.p);
    wr64(rt, RT_IR0 + IR_ERSTBA, erst.p);

    wr(op, OP_USBCMD, CMD_RS | (irq ? CMD_INTE : 0));
    if (wait_reg(op, OP_USBSTS, STS_HCH, 0, 100) < 0) {
        print("xhcid: the controller does not start\n");
        return -1;
    }
    uint32_t n2 = 0, n3 = 0;
    for (uint32_t p = 1; p <= max_ports; p++) {
        if (port_major[p] == 3)
            n3++;
        else
            n2++;
    }
    rat_printf("xhcid: xHCI %x.%x, %u ports (%u USB 2, %u USB 3), %u slots, %u-byte contexts\n",
               rd(cap, 0) >> 24, (rd(cap, 0) >> 16) & 0xFF, max_ports, n2, n3, max_slots,
               ctx_size);
    return 0;
}

/* The messages: the controller's interrupt (the main loop reads the events
   then), audiod's, inputd's; first those that came during a transfer. */
static void messages(int waiting)
{
    struct rat_message m;
    /* Those here now: handling one may need a transfer, and more may come
       meanwhile; the disks and ports want their turn too. */
    for (int n = nheld; n > 0 && nheld; n--) {
        int64_t from = held[0].from;
        m = held[0].m;
        nheld--;
        for (int i = 0; i < nheld; i++)
            held[i] = held[i + 1];
        if (!usbsnd_message(from, &m))
            pad_message(&m);
    }
    int64_t from = waiting ? sys_receive_poll(&m) : -1;
    if (from >= 0 && !is_interrupt(from, &m) && !usbsnd_message(from, &m))
        pad_message(&m);
}

int main(uint64_t regs_vbase, uint64_t arg1)
{
    irq = (uint8_t)arg1;
    cap = (volatile uint8_t *)regs_vbase;
    if (bring_up() < 0)
        return 1;

    /* Power the ports (if the controller switches them), let devices
       connect, then set up what is there. */
    for (uint32_t p = 1; p <= max_ports; p++) {
        uint32_t sc = rd(op, OP_PORTSC(p));
        if (!(sc & PORT_PP))
            wr(op, OP_PORTSC(p), (sc & PORT_KEEP) | PORT_PP);
    }
    sys_sleep(100);
    for (uint32_t p = 1; p <= max_ports; p++)
        root_port_check(p);
    int n = 0;
    for (int i = 0; i < MAX_DEVS; i++)
        n += devs[i].used;
    rat_printf("xhcid: %d device%s set up\n", n, n == 1 ? "" : "s");

    /* Then: reports, devices plugged in and out (root ports tell us with
       an event; hubs are asked every HUB_POLL_MS), Caps Lock's LED, and
       calls on "usb" (stor.c) and "midi" (midi.c): we wait for one, or for an
       interrupt, 5 ms (and up to two timer ticks) at most. */
    sys_register("usb");
    sys_register("midi");
    static uint8_t call[STOR_CALL_MAX];
    int64_t next_hub_poll = 0;
    for (;;) {
        struct event e;
        while (next_event(&e)) {
            if (ev_type(&e) == TRB_EV_PORT)
                port_event((uint32_t)(e.param >> 24) & 0xFF);
            else if (ev_type(&e) == TRB_EV_TRANSFER && ev_dci(&e) != 1)
                hid_event(&e);
        }
        for (uint32_t p = 1; p <= max_ports; p++)
            if (port_pending[p]) {
                port_pending[p] = 0;
                root_port_check(p);
            }
        if (sys_clock() >= next_hub_poll) {
            for (int i = 0; i < MAX_DEVS; i++)
                if (devs[i].used && devs[i].hub_ports)
                    hub_poll(i);
            next_hub_poll = sys_clock() + (int64_t)HUB_POLL_MS * 1000000;
        }
        for (int i = 0; i < MAX_DEVS; i++)      /* after every keyboard is up */
            if (devs[i].used && devs[i].new_stor) {
                devs[i].new_stor = 0;
                stor_attach(i);
            }
        hid_leds();
        hid_replug();
        padfeed_tick();
        stor_tick();
        midi_tick();
        for (int i = 0; i < MAX_DEVS && !usbsnd_busy(); i++)
            if (devs[i].used && devs[i].sound == 1 && usbsnd_attach(i) < 0)
                devs[i].sound = 2;
        usbsnd_tick();
        messages(0);
        struct rat_accept a = { .buffer = (uint64_t)call, .buffer_len = sizeof call,
                                .flags = RAT_ACCEPT_MESSAGES | RAT_ACCEPT_TID, .timeout_ms = 5 };
        int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
        uint64_t len = a.request_len < sizeof call ? a.request_len : sizeof call;
        if (client >= 0 && !midi_call(RAT_REPLY_TO_THREAD | a.client_tid, call, len))
            stor_call((uint64_t)client, a.client_uid, call, a.request_len);
        else if (client == RAT_EMSG)
            messages(1);
    }
}
