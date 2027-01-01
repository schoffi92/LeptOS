/*
 * rtl8168d - driver for Realtek's PCI Express Ethernet chips: the gigabit
 * RTL8111/8168 (PCI 10ec:8168, 10ec:8161) and the Fast Ethernet RTL8101/
 * 8102 (10ec:8136). Very many PC motherboards have one.
 *
 * NOT YET TRIED ON A REAL CHIP: no emulator has one. It is written from
 * Realtek's register layout (the RTL8169/8168 datasheets) with Linux's
 * r8169 as a reference for the order of things, and kept to what all these
 * chips share. What it leaves out: the per-version PHY settings and the
 * PHY firmware patches Linux loads for some versions (we trust the PHY as
 * the BIOS left it, which negotiates the link by itself), jumbo frames,
 * checksum offload and power management.
 *
 * Like e1000d, the chip moves frames by DMA through two rings of
 * descriptors, but Realtek's descriptors carry an OWN bit instead of head
 * and tail registers:
 *
 *   receive ring:  every descriptor points to a 2 KiB buffer and starts
 *                  owned by the chip (OWN = 1). The chip fills one, writes
 *                  the frame's length and status and clears OWN; we copy
 *                  the frame out and set OWN again.
 *   transmit ring: we fill the buffer and descriptor at our tail, set OWN
 *                  and knock on TxPoll; the chip sends it and clears OWN.
 *   The last descriptor of each ring has EOR (end of ring): after it the
 *   chip starts over at the first.
 *
 * It speaks <rat/nic.h> as "eth0", to one client (root only).
 *
 * The kernel mapped the chip's registers (its first memory BAR: BAR2 on an
 * 8168) at arg0: main(arg0, arg1), arg1 = RAT_NIC_ARG(IRQ, device ID).
 */

#include <rat/nic.h>
#include <rat/nic_ids.h>
#include "rat.h"

/* ---- Registers (offsets in the memory BAR) --------------------------------- */
#define IDR0        0x00        /* the MAC address, 6 bytes */
#define MAR0        0x08        /* multicast filter, 8 bytes */
#define TNPDS_LO    0x20        /* transmit ring (normal priority): base, low and high */
#define TNPDS_HI    0x24
#define CHIPCMD     0x37        /* 8 bits */
#define TPPOLL      0x38        /* 8 bits: "transmit something" */
#define INTRMASK    0x3C        /* 16 bits */
#define INTRSTATUS  0x3E        /* 16 bits; write 1s to clear */
#define TXCONFIG    0x40
#define RXCONFIG    0x44
#define CFG9346     0x50        /* 8 bits: unlocks the configuration registers */
#define PHYSTATUS   0x6C        /* 8 bits */
#define RXMAXSIZE   0xDA        /* 16 bits */
#define CPLUSCMD    0xE0        /* 16 bits */
#define RDSAR_LO    0xE4        /* receive ring: base, low and high */
#define RDSAR_HI    0xE8

#define CMD_RESET   0x10
#define CMD_RX_EN   0x08
#define CMD_TX_EN   0x04
#define TPPOLL_NPQ  0x40        /* the normal-priority queue has frames */
#define CFG_UNLOCK  0xC0
#define CFG_LOCK    0x00

#define INT_RX_OK       0x0001
#define INT_RX_ERR      0x0002
#define INT_TX_OK       0x0004
#define INT_TX_ERR      0x0008
#define INT_RX_OVERFLOW 0x0010  /* no free receive descriptor */
#define INT_LINK_CHG    0x0020
#define INT_RX_FIFO     0x0040
#define INT_SYS_ERR     0x8000  /* a PCI error: the chip stops */

#define RX_ACCEPT_MYPHYS    0x02
#define RX_ACCEPT_BROADCAST 0x08
#define RX_DMA_UNLIMITED    (7u << 8)
#define RX_MULTI_EN         (1u << 14)  /* 8168: fetch several descriptors at once */
#define RX128_INT_EN        (1u << 15)
#define TX_DMA_UNLIMITED    (7u << 8)
#define TX_IFG_NORMAL       (3u << 24)  /* the standard inter-frame gap */

#define CPLUS_RX_VLAN   (1u << 6)       /* strip VLAN tags: we want frames as sent */

#define PHY_FULL_DUPLEX 0x01
#define PHY_LINK        0x02
#define PHY_10          0x04
#define PHY_100         0x08
#define PHY_1000        0x10

/* ---- Descriptors (16 bytes; the chip reads and writes them) ----------------- */
struct desc {
    volatile uint32_t opts1;    /* OWN, EOR, FS, LS, and the size or length */
    volatile uint32_t opts2;    /* VLAN tag: unused */
    volatile uint64_t addr;     /* physical address of the buffer */
};

#define DESC_OWN    (1u << 31)  /* the chip's */
#define DESC_EOR    (1u << 30)  /* the ring's last */
#define DESC_FS     (1u << 29)  /* the frame's first buffer */
#define DESC_LS     (1u << 28)  /* the frame's last buffer */
#define RX_RES      (1u << 21)  /* receive error summary (CRC, runt, ...) */
#define DESC_LEN    0x3FFF

#define NRX     32
#define NTX     16
#define BUFSZ   2048
#define RX_MAX  1536            /* longest frame we take (with CRC): bigger ones dropped */

static volatile uint8_t *regs;
static uint8_t irq;
static const struct rat_nic_id *card;
static struct desc *rx, *tx;
static uint8_t *rxbuf, *txbuf;
static uint64_t rxbuf_pa, txbuf_pa;
static uint32_t rx_next, tx_tail;
static uint8_t mac[6];

static int64_t client = -1;
static int notified;

static uint8_t  r8(uint32_t o)  { return *(volatile uint8_t *)(regs + o); }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(regs + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(regs + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

/* The chip's version, as Realtek encodes it in TxConfig (the "XID"). */
static uint32_t xid(void)
{
    return (r32(TXCONFIG) >> 20) & 0x7CF;
}

static void rx_give(uint32_t i)
{
    rx[i].opts2 = 0;
    rx[i].addr = rxbuf_pa + (uint64_t)i * BUFSZ;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);    /* the address first, then OWN */
    rx[i].opts1 = DESC_OWN | (i == NRX - 1 ? DESC_EOR : 0) | BUFSZ;
}

/* Reset the chip, set it and the rings up: at first, and again when it
   stopped (a PCI error). */
static int chip_init(void)
{
    w16(INTRMASK, 0);
    w8(CHIPCMD, CMD_RESET);
    for (int i = 0; i < 100 && (r8(CHIPCMD) & CMD_RESET); i++)
        sys_sleep(1);
    if (r8(CHIPCMD) & CMD_RESET)
        return -1;
    w16(INTRSTATUS, 0xFFFF);

    for (int i = 0; i < 6; i++)                 /* loaded from the EEPROM at power-on */
        mac[i] = r8(IDR0 + i);
    int any = 0;
    for (int i = 0; i < 6; i++)
        any |= mac[i] != 0 && mac[i] != 0xFF;
    if (!any)
        return -3;

    static struct rat_dma ring, rb, tb;         /* kept: there is no second lot */
    if (!ring.vaddr) {
        struct rat_dma a, b, c;
        if (sys_dma_alloc(4096, &a) < 0 || sys_dma_alloc(NRX * BUFSZ, &b) < 0 ||
            sys_dma_alloc(NTX * BUFSZ, &c) < 0)
            return -2;
        ring = a, rb = b, tb = c;
    }
    rx = (struct desc *)ring.vaddr;                     /* 512 bytes at 0 (256-aligned) */
    tx = (struct desc *)(ring.vaddr + 1024);            /* 256 bytes at 1024 */
    rxbuf = (uint8_t *)rb.vaddr, rxbuf_pa = rb.paddr;
    txbuf = (uint8_t *)tb.vaddr, txbuf_pa = tb.paddr;
    for (uint32_t i = 0; i < NRX; i++)
        rx_give(i);
    for (uint32_t i = 0; i < NTX; i++) {
        tx[i].addr = txbuf_pa + (uint64_t)i * BUFSZ;
        tx[i].opts2 = 0;
        tx[i].opts1 = i == NTX - 1 ? DESC_EOR : 0;      /* ours: free */
    }
    rx_next = tx_tail = 0;

    w8(CFG9346, CFG_UNLOCK);
    uint64_t tpa = ring.paddr + 1024;
    w32(TNPDS_LO, (uint32_t)tpa);
    w32(TNPDS_HI, (uint32_t)(tpa >> 32));
    w32(RDSAR_LO, (uint32_t)ring.paddr);
    w32(RDSAR_HI, (uint32_t)(ring.paddr >> 32));
    w16(RXMAXSIZE, RX_MAX);
    w16(CPLUSCMD, r16(CPLUSCMD) & ~CPLUS_RX_VLAN);
    w32(MAR0, 0);                               /* no multicast groups */
    w32(MAR0 + 4, 0);

    /* Receiving and sending on, then their settings (the 8168 wants them
       in this order). */
    w8(CHIPCMD, CMD_TX_EN | CMD_RX_EN);
    w32(TXCONFIG, TX_DMA_UNLIMITED | TX_IFG_NORMAL);
    uint32_t rxcfg = RX_DMA_UNLIMITED | RX_ACCEPT_MYPHYS | RX_ACCEPT_BROADCAST | RX128_INT_EN;
    if (card->device != 0x8136)                 /* (not on the Fast Ethernet 8101/8102) */
        rxcfg |= RX_MULTI_EN;
    w32(RXCONFIG, rxcfg);
    w8(CFG9346, CFG_LOCK);

    w16(INTRMASK, INT_RX_OK | INT_RX_ERR | INT_TX_ERR | INT_RX_OVERFLOW | INT_LINK_CHG |
                  INT_RX_FIFO | INT_SYS_ERR);
    return 0;
}

static uint32_t link_speed(uint8_t ps)
{
    return ps & PHY_1000 ? 1000 : ps & PHY_100 ? 100 : ps & PHY_10 ? 10 : 0;
}

static int64_t send_frame(const uint8_t *frame, uint32_t len)
{
    if (len < 14 || len > NIC_FRAME_MAX)
        return RAT_EINVAL;
    struct desc *d = &tx[tx_tail];
    for (int i = 0; i < 100000 && (d->opts1 & DESC_OWN); i++)
        ;                                       /* still being sent: the ring is full */
    if (d->opts1 & DESC_OWN)
        return RAT_EFULL;
    uint32_t n = len < NIC_FRAME_MIN ? NIC_FRAME_MIN : len;    /* we pad short ones */
    uint8_t *b = txbuf + (uint64_t)tx_tail * BUFSZ;
    memcpy(b, frame, len);
    if (n > len)
        memset(b + len, 0, n - len);
    d->opts2 = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    d->opts1 = DESC_OWN | DESC_FS | DESC_LS | (tx_tail == NTX - 1 ? DESC_EOR : 0) | n;
    tx_tail = (tx_tail + 1) % NTX;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);    /* the descriptor first, then the knock */
    w8(TPPOLL, TPPOLL_NPQ);
    return 0;
}

static uint32_t recv_frame(uint8_t *out)
{
    for (;;) {
        struct desc *d = &rx[rx_next];
        uint32_t s = d->opts1;
        if (s & DESC_OWN)
            return 0;                           /* still the chip's: nothing waiting */
        uint32_t len = s & DESC_LEN;            /* with the 4-byte CRC */
        int whole = (s & DESC_FS) && (s & DESC_LS) && !(s & RX_RES) && len >= 4 + 14 &&
                    len - 4 <= NIC_FRAME_MAX;
        if (whole)
            memcpy(out, rxbuf + (uint64_t)rx_next * BUFSZ, len - 4);
        rx_give(rx_next);
        rx_next = (rx_next + 1) % NRX;
        if (whole)
            return len - 4;                     /* else: a broken frame, skip it */
    }
}

/* Tell netd that frames wait: once, until it has fetched them all. Its
   mailbox may be full (any program can send to it): then we try again soon
   (main), or nobody would fetch them, and a full ring raises no interrupt
   any more. */
static int waiting(void)
{
    return client >= 0 && !notified && !(rx[rx_next].opts1 & DESC_OWN);
}

static void tell_client(void)
{
    if (!waiting())
        return;
    struct rat_message m = { .type = NIC_MSG_RX };
    int64_t r = sys_send((uint64_t)client, &m);
    if (r == 0)
        notified = 1;
    else if (r == RAT_ENOPROC)
        client = -1;                            /* netd ended; the next one subscribes */
}

static uint16_t on_irq(void)
{
    /* Until nothing is left: an MSI is sent only when the status goes from
       nothing to something, so a cause that came between our read and our
       acknowledgement would be the last we hear of. */
    uint16_t cause = 0, now;
    for (int i = 0; i < 32 && (now = r16(INTRSTATUS)) != 0; i++) {
        if (now == 0xFFFF)
            return 0;                           /* the chip is gone (or asleep) */
        w16(INTRSTATUS, now);                   /* acknowledge what we saw */
        cause |= now;
    }
    if (cause & INT_LINK_CHG) {
        uint8_t ps = r8(PHYSTATUS);
        if (ps & PHY_LINK)
            rat_printf("rtl8168d: link up, %u Mbit/s%s\n", link_speed(ps),
                       ps & PHY_FULL_DUPLEX ? ", full duplex" : "");
        else
            print("rtl8168d: link down\n");
    }
    if (cause & INT_SYS_ERR) {                  /* it stopped */
        static int resets;
        if (resets < 100) {
            resets++;
            int r = chip_init();
            rat_printf("rtl8168d: PCI error reported by the chip; %s\n",
                       r < 0 ? "it does not reset" : "reset");
        }
    }
    return cause;                               /* (frames: tell_client, in main) */
}

/* Until the first interrupt arrives we also look at the chip every
   POLL_MS, as e1000d does (an interrupt that never comes still leaves a
   working network). */
#define POLL_MS 10
static int irq_seen;

#define HDR(type) __builtin_offsetof(type, frame)

static struct nic_request rq;
static struct nic_reply rp;

int main(uint64_t arg0, uint64_t arg1)
{
    regs = (volatile uint8_t *)arg0;
    irq = RAT_NIC_ARG_IRQ(arg1);
    card = rat_nic_find(0x10EC, RAT_NIC_ARG_DEVICE(arg1));
    if (!card || card->family != RAT_NIC_RTL8168) {
        rat_printf("rtl8168d: not a Realtek RTL8168 (device %04x)\n", RAT_NIC_ARG_DEVICE(arg1));
        return 1;
    }

    uint32_t version = xid();
    int r = chip_init();
    if (r < 0) {
        rat_printf("rtl8168d: chip version %03x: %s\n", version,
                   r == -2 ? "no memory for the rings"
                   : r == -3 ? "no MAC address" : "the chip did not reset");
        return 1;
    }
    uint8_t ps = r8(PHYSTATUS);
    rat_printf("rtl8168d: %s, chip version %03x, MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s, "
               "IRQ %u\n", card->name, version, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
               ps & PHY_LINK ? "up" : "down", irq);
    if (sys_register(NIC_NAME) < 0) {
        print("rtl8168d: cannot register as " NIC_NAME "\n");
        return 1;
    }

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        tell_client();
        int64_t from = sys_accept_timeout(&rq, sizeof rq, &len, 1, &uid, &gid,
                                          irq_seen && !waiting() ? 0 : POLL_MS);
        if (from == RAT_ETIMEOUT) {             /* no interrupt yet: look ourselves */
            static int found, told;
            if (irq_seen)
                continue;                       /* (only to tell netd again) */
            if (on_irq() && ++found >= 3 && !told) {
                told = 1;
                if (irq == 0xFF)
                    rat_printf("rtl8168d: no interrupt; checking the chip every %d ms\n",
                               POLL_MS);
                else
                    rat_printf("rtl8168d: IRQ %u does not arrive; checking the chip every "
                               "%d ms\n", irq, POLL_MS);
            }
            continue;
        }
        if (from == RAT_EMSG) {                 /* not a call: our IRQ, most likely */
            struct rat_message m;
            if (sys_receive(&m) == RAT_KERNEL_PID && m.type == RAT_MSG_IRQ) {
                irq_seen = 1;
                on_irq();
                sys_irq_ack(irq);
            }
            continue;
        }
        if (from < 0)
            continue;

        rp.status = 0;
        rp.len = 0;
        size_t rlen = HDR(struct nic_reply);
        if (uid != 0) {
            rp.status = RAT_EPERM;              /* raw frames: root only */
        } else if (len < HDR(struct nic_request)) {
            rp.status = RAT_EINVAL;
        } else if (rq.op == NIC_INFO) {
            uint8_t s = r8(PHYSTATUS);
            memcpy(rp.mac, mac, 6);
            rp.link_up = (s & PHY_LINK) != 0;
            rp.speed = rp.link_up ? link_speed(s) : 0;
        } else if (rq.op == NIC_SUBSCRIBE) {
            client = from;
            notified = 0;
        } else if (rq.op == NIC_SEND) {
            rp.status = len < HDR(struct nic_request) + rq.len ? RAT_EINVAL
                                                               : send_frame(rq.frame, rq.len);
        } else if (rq.op == NIC_RECV) {
            rp.len = recv_frame(rp.frame);
            rlen += rp.len;
            if (!rp.len)
                notified = 0;                   /* drained: the next frame gets a notice */
        } else {
            rp.status = RAT_EINVAL;
        }
        sys_reply((uint64_t)from, &rp, rlen);
    }
}
