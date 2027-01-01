/*
 * e1000d - driver for Intel's PRO/1000 family of network cards
 * (rat/nic_ids.h has the IDs):
 *
 *   8254x  the PCI cards: VirtualBox's "Intel PRO/1000 MT Desktop"
 *          (82540EM, 8086:100E), 82543GC, 82545EM; QEMU's "e1000"
 *   82574  the PCIe 82574L/82583V; QEMU's "e1000e". MSI-X capable
 *   PCH    I217, I218, I219: the Ethernet built into Intel's chipsets
 *          (most Intel desktops and laptops since 2013). Written from
 *          Intel's documentation and Linux's e1000e as a reference for the
 *          start-up order, and not yet tried on such a PC
 *
 * All three use the same registers for what we do and the same "legacy"
 * descriptors below; they differ in starting up (see card_init).
 *
 * The card moves Ethernet frames between the cable and memory by itself
 * (DMA). We give it two rings of descriptors in memory, each descriptor
 * pointing to a 2 KiB buffer:
 *
 *   receive ring:  buffers the card may fill. The card owns the descriptors
 *                  from its head (RDH) up to our tail (RDT); when a frame
 *                  has arrived in one it sets "descriptor done" (DD) in it,
 *                  moves its head on and raises an interrupt. We copy the
 *                  frame out and hand the descriptor back by moving RDT.
 *   transmit ring: frames we want sent. We fill the buffer and descriptor
 *                  at our tail (TDT) and move TDT on; the card sends what
 *                  lies between its head (TDH) and TDT, setting DD in each
 *                  descriptor it is done with.
 *
 * Head and tail are indices, so "the ring is full" and "the ring is empty"
 * are both just comparisons -- one descriptor is always left unused, so
 * that head == tail can only mean empty.
 *
 * It speaks <rat/nic.h> as "eth0", to one client (root only).
 *
 * The kernel mapped the card's registers (BAR0, 128 KiB) at arg0:
 *   main(arg0, arg1): arg0 = where the registers are, arg1 =
 *   RAT_NIC_ARG(IRQ, the PCI device ID).
 * IRQs from 16 up are MSI or MSI-X (one vector; the kernel set it up).
 * Register names and bits follow Intel's "PCI/PCI-X Family of Gigabit
 * Ethernet Controllers Software Developer's Manual" (the 8254x SDM).
 */

#include <rat/nic.h>
#include <rat/nic_ids.h>
#include "rat.h"

/* ---- Registers (offsets in BAR0) ------------------------------------------ */
#define CTRL    0x0000      /* device control */
#define STATUS  0x0008
#define EERD    0x0014      /* EEPROM read */
#define CTRL_EXT 0x0018     /* extended device control */
#define MDIC    0x0020      /* PHY register access (MDI control) */
#define FEXTNVM3 0x003C     /* PCH: future extended NVM 3 */
#define IVAR    0x00E4      /* 82574: which MSI-X vector each cause uses */
#define EXTCNF_CTRL 0x0F00  /* PCH: extended configuration control (SW flag) */
#define FWSM    0x5B54      /* PCH: firmware semaphore (the ME's state) */
#define H2ME    0x5B50      /* PCH: host to ME */
#define ICR     0x00C0      /* interrupt cause: reading it clears it */
#define IMS     0x00D0      /* interrupt mask set: 1 bits enable */
#define IMC     0x00D8      /* interrupt mask clear */
#define RCTL    0x0100      /* receive control */
#define TCTL    0x0400      /* transmit control */
#define TIPG    0x0410      /* transmit inter-packet gap */
#define RDBAL   0x2800      /* receive ring: base (low, high), length, head, tail */
#define RDBAH   0x2804
#define RDLEN   0x2808
#define RDH     0x2810
#define RDT     0x2818
#define TDBAL   0x3800      /* transmit ring: the same five */
#define TDBAH   0x3804
#define TDLEN   0x3808
#define TDH     0x3810
#define TDT     0x3818
#define MTA     0x5200      /* multicast table: 128 words */
#define RAL0    0x5400      /* receive address 0: the MAC, low 4 bytes */
#define RAH0    0x5404      /*   high 2 bytes, bit 31 = valid */

#define CTRL_ASDE   (1u << 5)   /* auto-detect speed */
#define CTRL_SLU    (1u << 6)   /* set link up */
#define CTRL_LANPHYPC_OVERRIDE (1u << 16)   /* PCH: drive the PHY's power control */
#define CTRL_LANPHYPC_VALUE    (1u << 17)
#define CTRL_RST    (1u << 26)  /* reset the whole card (clears itself) */

#define CTRL_EXT_LPCD     (1u << 2)     /* PCH: the LANPHYPC toggle is done */
#define CTRL_EXT_DRV_LOAD (1u << 28)    /* tell the firmware a driver runs the card */
#define CTRL_EXT_PBA_CLR  (1u << 31)    /* 82574 with MSI-X: clear pending bits */

#define EXTCNF_SWFLAG     (1u << 5)     /* PCH: software owns the PHY and reset */
#define FWSM_ULP_CFG_DONE (1u << 10)
#define FWSM_FW_VALID     (1u << 15)    /* PCH: the Management Engine runs */
#define H2ME_ULP          (1u << 11)
#define H2ME_ENFORCE      (1u << 12)
#define STATUS_LAN_INIT_DONE (1u << 9)  /* PCH: done loading its settings after reset */

#define MDIC_READ   (2u << 26)
#define MDIC_READY  (1u << 28)
#define MDIC_ERROR  (1u << 30)
#define PCH_PHY     2           /* the PHY's address on a PCH's MDIO bus */

#define STATUS_FD   (1u << 0)
#define STATUS_LU   (1u << 1)   /* link up */

#define RCTL_EN     (1u << 1)
#define RCTL_BAM    (1u << 15)  /* accept broadcast frames */
#define RCTL_SECRC  (1u << 26)  /* strip the CRC: we never see it */
                                /* BSIZE (bits 17:16) = 00: 2048-byte buffers */

#define TCTL_EN     (1u << 1)
#define TCTL_PSP    (1u << 3)   /* pad short packets to 64 bytes */
#define TCTL_CT     (0x0Fu << 4)    /* collision threshold (the manual's value) */
#define TCTL_COLD   (0x40u << 12)   /* collision distance, full duplex */

#define INT_TXDW    (1u << 0)   /* a transmit descriptor was written back */
#define INT_LSC     (1u << 2)   /* link status changed */
#define INT_RXDMT0  (1u << 4)   /* receive ring running low */
#define INT_RXO     (1u << 6)   /* receive overrun: frames were lost */
#define INT_RXT0    (1u << 7)   /* a frame arrived */
#define INT_RXQ0    (1u << 20)  /* 82574, MSI-X: receive queue 0 */
#define INT_TXQ0    (1u << 22)  /*   transmit queue 0 */
#define INT_OTHER   (1u << 24)  /*   the rest (link status) */

/* ---- Descriptors (16 bytes each, as the card reads and writes them) ------- */
struct rx_desc {
    volatile uint64_t addr;     /* physical address of the buffer */
    volatile uint16_t length;   /* written by the card: bytes received */
    volatile uint16_t checksum;
    volatile uint8_t  status;   /* bit 0 DD: done; bit 1 EOP: end of the frame */
    volatile uint8_t  errors;
    volatile uint16_t special;
};

struct tx_desc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint8_t  cso;
    volatile uint8_t  cmd;      /* EOP | IFCS | RS */
    volatile uint8_t  status;   /* bit 0 DD: sent (because we asked with RS) */
    volatile uint8_t  css;
    volatile uint16_t special;
};

#define DESC_DD     0x01
#define DESC_EOP    0x02
#define CMD_EOP     0x01        /* this buffer ends the frame */
#define CMD_IFCS    0x02        /* the card appends the CRC */
#define CMD_RS      0x08        /* report status: set DD when sent */

#define NRX     32              /* 32 x 2 KiB = 64 KiB: one DMA allocation */
#define NTX     16
#define BUFSZ   2048

static volatile uint8_t *regs;
static uint8_t irq;
static const struct rat_nic_id *card;   /* which one, and its family */
static struct rx_desc *rx;
static struct tx_desc *tx;
static uint8_t *rxbuf, *txbuf;          /* virtual addresses of the buffers */
static uint64_t rxbuf_pa, txbuf_pa;     /* and physical, for the card */
static uint32_t rx_next;                /* the next receive descriptor to look at */
static uint32_t tx_tail;                /* where our next frame goes */
static uint8_t mac[6];

static int64_t client = -1;             /* who gets NIC_MSG_RX notices */
static int notified;                    /* a notice is out, not yet answered by NIC_RECV */

static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

/* One 16-bit word of the EEPROM (where the MAC is stored at words 0-2).
   The 82574 moved the address up and DONE down; a PCH keeps its settings
   in the BIOS's flash chip and has no EERD at all. */
static int eeprom_read(uint8_t addr, uint16_t *out)
{
    if (card->family == RAT_NIC_PCH)
        return -1;
    int e = card->family == RAT_NIC_82574;
    w32(EERD, 1u | (uint32_t)addr << (e ? 2 : 8));      /* START, and the word's address */
    for (int i = 0; i < 100000; i++) {
        uint32_t v = r32(EERD);
        if (v & (e ? 1u << 1 : 1u << 4)) {             /* DONE */
            *out = (uint16_t)(v >> 16);
            return 0;
        }
    }
    return -1;
}

static int read_mac(void)
{
    /* After a reset the card loads receive address 0 from the EEPROM. */
    uint32_t lo = r32(RAL0), hi = r32(RAH0);
    if (hi & (1u << 31)) {
        for (int i = 0; i < 4; i++) mac[i] = (uint8_t)(lo >> (8 * i));
        mac[4] = (uint8_t)hi;
        mac[5] = (uint8_t)(hi >> 8);
        return 0;
    }
    for (uint8_t w = 0; w < 3; w++) {           /* else ask the EEPROM ourselves */
        uint16_t v;
        if (eeprom_read(w, &v) < 0) return -1;
        mac[2 * w] = (uint8_t)v;
        mac[2 * w + 1] = (uint8_t)(v >> 8);
    }
    w32(RAL0, (uint32_t)mac[0] | mac[1] << 8 | mac[2] << 16 | (uint32_t)mac[3] << 24);
    w32(RAH0, (uint32_t)mac[4] | mac[5] << 8 | 1u << 31);
    return 0;
}

/* ---- PCH (I217/I218/I219) start-up ----------------------------------------
   A PCH's MAC is in the chipset and its PHY a separate chip; the Management
   Engine (ME) firmware may share both. Before a reset we take the software
   flag (EXTCNF_CTRL), so the ME does not reset or use the PHY meanwhile. The
   PHY may also be asleep in Ultra Low Power mode (ULP: left so by the last
   OS, or with no cable): with an ME we ask it to wake the PHY (H2ME); without
   one, or if the PHY still does not answer, we power-cycle it through
   LANPHYPC. The order follows Linux's e1000e (ich8lan.c). */

static int swflag_take(void)
{
    for (int i = 0; i < 100; i++) {             /* the ME may hold it: up to 1 s */
        w32(EXTCNF_CTRL, r32(EXTCNF_CTRL) | EXTCNF_SWFLAG);
        if (r32(EXTCNF_CTRL) & EXTCNF_SWFLAG)
            return 0;
        sys_sleep(10);
    }
    return -1;
}

static void swflag_give(void)
{
    w32(EXTCNF_CTRL, r32(EXTCNF_CTRL) & ~EXTCNF_SWFLAG);
}

/* PHY register `reg`, or -1 if the PHY does not answer. */
static int phy_read(uint32_t reg)
{
    w32(MDIC, MDIC_READ | PCH_PHY << 21 | reg << 16);
    for (int i = 0; i < 640; i++) {             /* the PHY answers in microseconds */
        uint32_t v = r32(MDIC);
        if (v & MDIC_READY)
            return v & MDIC_ERROR ? -1 : (int)(v & 0xFFFF);
        sys_sleep(1);
    }
    return -1;
}

static int phy_answers(void)
{
    if (swflag_take() < 0)
        return 0;
    int id = phy_read(2);                       /* PHY identifier, high half */
    swflag_give();
    return id > 0 && id != 0xFFFF;
}

/* Power-cycle the PHY: LANPHYPC low for a moment, then wait for it. */
static void lanphypc_toggle(void)
{
    uint32_t v = r32(FEXTNVM3);
    w32(FEXTNVM3, (v & ~(7u << 24)) | 1u << 24);    /* PHY config counter: 50 ms */
    v = r32(CTRL);
    w32(CTRL, (v | CTRL_LANPHYPC_OVERRIDE) & ~CTRL_LANPHYPC_VALUE);
    (void)r32(STATUS);
    sys_sleep(1);
    w32(CTRL, v & ~(CTRL_LANPHYPC_OVERRIDE | CTRL_LANPHYPC_VALUE));
    for (int i = 0; i < 20 && !(r32(CTRL_EXT) & CTRL_EXT_LPCD); i++)
        sys_sleep(5);
    sys_sleep(30);
}

static void pch_wake_phy(void)
{
    if (r32(FWSM) & FWSM_FW_VALID) {            /* an ME: it takes the PHY out of ULP */
        w32(H2ME, (r32(H2ME) & ~H2ME_ULP) | H2ME_ENFORCE);
        for (int i = 0; i < 30 && (r32(FWSM) & FWSM_ULP_CFG_DONE); i++)
            sys_sleep(10);
        w32(H2ME, r32(H2ME) & ~H2ME_ENFORCE);
    }
    if (!phy_answers()) {
        rat_printf("e1000d: the PHY does not answer; power-cycling it\n");
        lanphypc_toggle();
        if (!phy_answers())
            rat_printf("e1000d: the PHY still does not answer\n");
    }
}

static int reset(void)
{
    w32(IMC, 0xFFFFFFFF);                       /* no interrupts while we set up */
    if (card->family == RAT_NIC_PCH) {
        pch_wake_phy();
        w32(RCTL, 0);                           /* stop receiving and sending first */
        w32(TCTL, TCTL_PSP);
        sys_sleep(10);
        if (swflag_take() < 0)
            rat_printf("e1000d: the firmware holds the card; resetting anyway\n");
    }
    w32(CTRL, r32(CTRL) | CTRL_RST);            /* (a PCH's reset drops the SW flag) */
    sys_sleep(card->family == RAT_NIC_8254X ? 1 : 20);
    for (int i = 0; i < 1000 && (r32(CTRL) & CTRL_RST); i++)
        sys_sleep(1);
    if (r32(CTRL) & CTRL_RST)
        return -1;
    if (card->family == RAT_NIC_PCH) {          /* it reloads its settings from flash */
        for (int i = 0; i < 150 && !(r32(STATUS) & STATUS_LAN_INIT_DONE); i++)
            sys_sleep(1);
        w32(STATUS, r32(STATUS) & ~STATUS_LAN_INIT_DONE);
    } else {
        sys_sleep(10);
    }
    w32(IMC, 0xFFFFFFFF);                       /* the reset may have turned them on */
    (void)r32(ICR);
    if (card->family != RAT_NIC_8254X)          /* a driver is running the card now */
        w32(CTRL_EXT, r32(CTRL_EXT) | CTRL_EXT_DRV_LOAD);
    return 0;
}

static int card_init(void)
{
    if (reset() < 0)
        return -1;

    w32(CTRL, r32(CTRL) | CTRL_SLU | CTRL_ASDE);
    if (read_mac() < 0)
        return -3;                              /* (a PCH: no MAC from the firmware) */
    for (int i = 0; i < 128; i++)               /* no multicast groups */
        w32(MTA + 4 * i, 0);

    /* Memory the card can reach: one page for both rings, and the buffers. */
    struct rat_dma ring, rb, tb;
    if (sys_dma_alloc(4096, &ring) < 0 || sys_dma_alloc(NRX * BUFSZ, &rb) < 0 ||
        sys_dma_alloc(NTX * BUFSZ, &tb) < 0)
        return -2;
    rx = (struct rx_desc *)ring.vaddr;                  /* 512 bytes at offset 0 */
    tx = (struct tx_desc *)(ring.vaddr + 1024);         /* 256 bytes at 1024 */
    rxbuf = (uint8_t *)rb.vaddr, rxbuf_pa = rb.paddr;
    txbuf = (uint8_t *)tb.vaddr, txbuf_pa = tb.paddr;

    for (int i = 0; i < NRX; i++) {
        rx[i].addr = rxbuf_pa + (uint64_t)i * BUFSZ;
        rx[i].status = 0;
    }
    w32(RDBAL, (uint32_t)ring.paddr);
    w32(RDBAH, (uint32_t)(ring.paddr >> 32));
    w32(RDLEN, NRX * sizeof(struct rx_desc));
    w32(RDH, 0);
    w32(RDT, NRX - 1);                          /* all but one are the card's to fill */
    rx_next = 0;
    w32(RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);

    for (int i = 0; i < NTX; i++) {
        tx[i].addr = txbuf_pa + (uint64_t)i * BUFSZ;
        tx[i].cmd = 0;
        tx[i].status = DESC_DD;                 /* free */
    }
    uint64_t tpa = ring.paddr + 1024;
    w32(TDBAL, (uint32_t)tpa);
    w32(TDBAH, (uint32_t)(tpa >> 32));
    w32(TDLEN, NTX * sizeof(struct tx_desc));
    w32(TDH, 0);
    w32(TDT, 0);                                /* nothing to send yet */
    tx_tail = 0;
    w32(TCTL, TCTL_EN | TCTL_PSP | TCTL_CT | TCTL_COLD);
    w32(TIPG, 10 | 8 << 10 | 6 << 20);          /* the manual's gaps for copper */

    uint32_t ims = INT_RXT0 | INT_RXO | INT_RXDMT0 | INT_LSC;
    if (card->family == RAT_NIC_82574 && irq >= 16) {
        /* MSI-X (or MSI): every cause on vector 0, the one the kernel set
           up -- in IVAR, 4 bits a cause: the vector and "valid" (8). */
        w32(IVAR, 0x8u | 0x8u << 8 | 0x8u << 16);       /* RxQ0, TxQ0, other */
        w32(CTRL_EXT, r32(CTRL_EXT) | CTRL_EXT_PBA_CLR);
        ims |= INT_RXQ0 | INT_OTHER;
    }
    w32(IMS, ims);
    return 0;
}

static uint32_t link_speed(uint32_t st)
{
    static const uint32_t mbit[4] = { 10, 100, 1000, 1000 };
    return mbit[(st >> 6) & 3];
}

/* Put one frame in the transmit ring. */
static int64_t send_frame(const uint8_t *frame, uint32_t len)
{
    if (len < 14 || len > NIC_FRAME_MAX)
        return RAT_EINVAL;
    /* The one after it must be free too: were all in use, the tail would
       meet the head, which says "empty", and the card would send nothing
       any more. */
    struct tx_desc *d = &tx[tx_tail];
    volatile struct tx_desc *next = &tx[(tx_tail + 1) % NTX];
    for (int i = 0; i < 100000 && !(next->status & DESC_DD); i++)
        ;                                       /* still being sent: the ring is full */
    if (!(next->status & DESC_DD) || !(d->status & DESC_DD))
        return RAT_EFULL;
    memcpy(txbuf + (uint64_t)tx_tail * BUFSZ, frame, len);
    d->length = (uint16_t)len;
    d->status = 0;
    d->cmd = CMD_EOP | CMD_IFCS | CMD_RS;
    tx_tail = (tx_tail + 1) % NTX;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);    /* descriptor first, then the tail */
    w32(TDT, tx_tail);
    return 0;
}

/* Take the next received frame (0: none waiting), and give its descriptor back. */
static uint32_t recv_frame(uint8_t *out)
{
    for (;;) {
        struct rx_desc *d = &rx[rx_next];
        if (!(d->status & DESC_DD))
            return 0;
        uint32_t len = d->length;
        int whole = (d->status & DESC_EOP) && !d->errors && len <= NIC_FRAME_MAX;
        if (whole)
            memcpy(out, rxbuf + (uint64_t)rx_next * BUFSZ, len);
        d->status = 0;
        w32(RDT, rx_next);                      /* the card may fill it again */
        rx_next = (rx_next + 1) % NRX;
        if (whole)
            return len;                         /* else: a broken frame, skip it */
    }
}

/* Tell netd that frames wait: once, until it has fetched them all. Its
   mailbox may be full (any program can send to it): then we try again soon
   (main), or nobody would fetch them, and a full ring raises no interrupt
   any more. */
static int waiting(void)
{
    return client >= 0 && !notified && (rx[rx_next].status & DESC_DD);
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

/* Returns the causes it found (0: the card had nothing to say). */
static uint32_t on_irq(void)
{
    uint32_t cause = r32(ICR);                  /* reading clears it */
    if (cause && card->family != RAT_NIC_8254X)
        w32(ICR, cause);                        /* and so does writing them back */
    if (cause & INT_LSC) {
        uint32_t st = r32(STATUS);
        rat_printf("e1000d: link %s\n", st & STATUS_LU ? "up" : "down");
    }
    return cause;                               /* (frames: tell_client, in main) */
}

/* Until the first interrupt arrives we also look at the card every
   POLL_MS. A UEFI firmware may leave the chipset's PCI interrupt router
   unprogrammed (it expects an APIC-aware system), so the line the card's
   config space names never fires; the 82540EM has no MSI to fall back on.
   (The newer cards have MSI, so this is for the old ones.) */
#define POLL_MS 10
static int irq_seen;

/* The fixed part of a request or reply, before the frame. */
#define HDR(type) __builtin_offsetof(type, frame)

static struct nic_request rq;
static struct nic_reply rp;

int main(uint64_t arg0, uint64_t arg1)
{
    regs = (volatile uint8_t *)arg0;
    irq = RAT_NIC_ARG_IRQ(arg1);
    card = rat_nic_find(0x8086, RAT_NIC_ARG_DEVICE(arg1));
    if (!card || card->family == RAT_NIC_RTL8168) {
        rat_printf("e1000d: not an Intel PRO/1000 (device %04x)\n", RAT_NIC_ARG_DEVICE(arg1));
        return 1;
    }

    int r = card_init();
    if (r < 0) {
        rat_printf("e1000d: %s\n", r == -2 ? "no memory for the rings"
                                   : r == -3 ? "no MAC address" : "the card did not reset");
        return 1;
    }
    uint32_t st = r32(STATUS);
    rat_printf("e1000d: %s, MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s, IRQ %u\n",
               card->name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
               st & STATUS_LU ? "up" : "down", irq);
    if (sys_register(NIC_NAME) < 0) {
        print("e1000d: cannot register as " NIC_NAME "\n");
        return 1;
    }

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        tell_client();
        int64_t from = sys_accept_timeout(&rq, sizeof rq, &len, 1, &uid, &gid,
                                          irq_seen && !waiting() ? 0 : POLL_MS);
        if (from == RAT_ETIMEOUT) {             /* no interrupt yet: look ourselves */
            /* A cause found once may just have beaten its interrupt here;
               found three times, the interrupt is not coming. */
            static int found, told;
            if (irq_seen)
                continue;                       /* (only to tell netd again) */
            if (on_irq() && ++found >= 3 && !told) {
                told = 1;
                if (irq == 0xFF)
                    rat_printf("e1000d: no interrupt; checking the card every %d ms\n", POLL_MS);
                else
                    rat_printf("e1000d: IRQ %u does not arrive; checking the card every %d ms\n",
                               irq, POLL_MS);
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
        size_t rlen = HDR(struct nic_reply);         /* most replies carry no frame */
        if (uid != 0) {
            rp.status = RAT_EPERM;              /* raw frames: root only */
        } else if (len < HDR(struct nic_request)) {
            rp.status = RAT_EINVAL;
        } else if (rq.op == NIC_INFO) {
            uint32_t s = r32(STATUS);
            memcpy(rp.mac, mac, 6);
            rp.link_up = (s & STATUS_LU) != 0;
            rp.speed = rp.link_up ? link_speed(s) : 0;
        } else if (rq.op == NIC_SUBSCRIBE) {
            client = from;
            notified = 0;
        } else if (rq.op == NIC_SEND) {
            rp.status = len < HDR(struct nic_request) + rq.len ? RAT_EINVAL : send_frame(rq.frame, rq.len);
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
