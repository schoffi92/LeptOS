#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * What xhcid.c shares with sound.c and midi.c: DMA memory, rings, isochronous
 * endpoints and pipes. (stor.h has the bulk part for stor.c.)
 */

/* One zeroed page the controller can reach. */
struct page {
    void *v;
    uint64_t p;
};

struct ring {
    volatile uint32_t *trb;     /* `size` x 4 dwords */
    uint64_t phys;
    uint32_t size;              /* entries, the last is the link (0: one page of them) */
    uint32_t idx, cycle;
};

/*
 * An isochronous endpoint: a packet at every interval, never repeated. Each
 * transfer (one TRB) has its own slot in a buffer; the transfers are counted
 * from 0, `queued` handed to the controller so far and `done` finished.
 */
#define ISO_RING 1024           /* TRBs: 4 pages */
#define ISO_PIECE 65536         /* RAT_DMA_MAX */
#define ISO_PIECES (ISO_RING / 2 * 4096 / ISO_PIECE)    /* the largest slot is 4 KiB */

struct iso {
    uint8_t  ep;                /* address; 0x80: IN */
    uint8_t  interval;          /* bInterval, as the descriptor has it */
    uint8_t  mult;              /* high speed: further packets in the same interval, 0-2 */
    uint16_t mps;               /* bytes in a packet, at most */
    int      open;              /* the controller knows it */
    struct ring ring;
    uint8_t *buf[ISO_PIECES];   /* slots * stride bytes, in pieces of `piece` */
    uint64_t buf_phys[ISO_PIECES];
    uint32_t piece, pieces;     /* piece: a power of two */
    uint32_t stride, slots;     /* both powers of two */
    uint32_t queued, done;
    uint32_t nth[ISO_RING];     /* which transfer is at this place of the ring */
    uint16_t len[ISO_RING / 2]; /* a slot's bytes: asked for */
};

/* ---- what xhcid.c does for a device's driver (dev: the device's index) ---- */

/* A control transfer: length bytes (a page at most) from or to data. The
   bytes moved, or -1. */
int xhc_control(int dev, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                void *data, uint16_t length);
int xhc_speed(int dev);         /* 1 full, 2 low, 3 high, 4 and up SuperSpeed */
const char *xhc_where(int dev);
const char *xhc_name(int dev);  /* "Akai LPK25": its maker's and its own (until the next call) */

/* A bulk or interrupt endpoint and a page for its transfers, which the
   driver divides as it likes. ep to interval are the driver's to fill in. */
struct pipe {
    uint8_t  ep;                /* address; 0x80: IN */
    uint8_t  type;              /* 2 bulk, 3 interrupt */
    uint8_t  interval;          /* bInterval, as the descriptor has it */
    uint16_t mps;               /* bytes in a packet, at most */
    struct ring ring;
    struct page buf;
};

#define XHC_SUCCESS 1           /* how a transfer ended (the driver's ..._event) */
#define XHC_SHORT   13          /* well, with fewer bytes than there was room for */

/* Tell the controller of n of them. 0 or -1. */
int xhc_pipe_open(int dev, struct pipe *const *pipes, int n);
/* A transfer of len bytes at `at` in the page. An event comes when it is over. */
void xhc_pipe_queue(int dev, struct pipe *p, uint32_t at, uint32_t len);
/* After a failed one: the endpoint goes on, with nothing queued. From the
   main loop only (it waits for the controller). */
void xhc_pipe_reset(int dev, struct pipe *p);

/* Interrupts: 1 once the controller has sent one; until then, and on a
   computer where it never does, we only look every 10 to 20 ms. */
int xhc_interrupts(void);

/* Tell the controller of the endpoint, or tell it afresh (nothing queued
   then); each transfer has room for `bytes`, `slots` of them. 0 or -1. */
int xhc_iso_open(int dev, struct iso *iso, uint32_t bytes, uint32_t slots);
void xhc_iso_close(int dev, struct iso *iso);

/* The buffer of the transfer that comes next, and queueing it. last: the end
   of a group, which is worth an interrupt. xhc_iso_go after some of them. */
uint8_t *xhc_iso_next(struct iso *iso);
uint8_t *xhc_iso_slot(const struct iso *iso, uint32_t slot);
void xhc_iso_queue(struct iso *iso, uint32_t bytes, int last);
void xhc_iso_go(int dev, struct iso *iso);
