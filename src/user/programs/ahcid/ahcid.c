/*
 * ahcid - AHCI (SATA) disk driver, in user space.
 *
 * Phase 2, step 5: read and write sectors, and serve the block protocol.
 *
 * The kernel mapped the controller's registers (the ABAR) into us at arg0.
 * We bring the port up, learn the disk's size with IDENTIFY, prove a
 * read/write round-trip, then register as a block device and answer the
 * same block_request/reply protocol as blockd -- so the filesystem can one
 * day live on a real disk instead of a RAM copy.
 *
 * Addresses handed to the controller are physical (sys_dma_alloc's paddr);
 * the matching virtual address (vaddr) is what our own code touches.
 *
 * One disk per driver: the kernel starts an ahcid for every disk on every
 * AHCI controller, and tells each in arg1 which port is its disk and which
 * name it gets: "sata<n>", numbered in the order found. Drivers of one
 * controller share its registers, each touching only its own port's. The
 * disk is also "disk", the name the system looks for its root under, when
 * it is the system's disk: the one whose MBR signature root= gives (the
 * low bits of arg1), or, without root=, simply sata0 (booting from the
 * ISO, as before).
 *
 * BLOCK_CLAIM: as diskpart does for a partition, the first client to claim
 * the disk is its only writer until it ends (the installer, while it lays
 * a disk out).
 *
 * CD and DVD drives (ATAPI, up to AHCI_DRIVES): SCSI commands in a PACKET
 * command (READ(10) of 2048-byte sectors, served as 512-byte blocks;
 * TEST UNIT READY and READ CAPACITY for the disc that is in; START STOP
 * UNIT to open the tray). They are served on the control name "ahci"
 * (rat/ahci.h), and satacd gives each its block device. One driver serves
 * them (arg1 says which), and no disk: those of the first controller that
 * has any. The drivers of a controller share its registers, so before one
 * ends it stops its port.
 */

#include "rat.h"
#include <rat/block.h>
#include <rat/ahci.h>

/* Host (HBA) registers. */
#define HBA_GHC  0x04
#define HBA_PI   0x0C
#define GHC_AE   (1u << 31)     /* AHCI enable */

/* Per-port registers live at 0x100 + port * 0x80. */
#define PX_CLB   0x00
#define PX_CLBU  0x04
#define PX_FB    0x08
#define PX_FBU   0x0C
#define PX_IS    0x10
#define PX_CMD   0x18
#define PX_TFD   0x20
#define PX_SIG   0x24
#define PX_SSTS  0x28
#define PX_SCTL  0x2C
#define PX_SERR  0x30
#define PX_CI    0x38

#define CMD_ST   (1u << 0)
#define CMD_FRE  (1u << 4)
#define CMD_FR   (1u << 14)
#define CMD_CR   (1u << 15)
#define CMD_ATAPI (1u << 24)    /* the device is ATAPI */

#define TFD_BSY  (1u << 7)
#define TFD_DRQ  (1u << 3)
#define TFD_ERR  (1u << 0)

#define IS_TFES  (1u << 30)

/* PxSIG: what is on the port. Only a plain ATA disk is ours. */
#define SIG_ATAPI 0xEB140101u   /* a CD or DVD drive */
#define SIG_SEMB  0xC33C0101u   /* an enclosure bridge */
#define SIG_PM    0x96690101u   /* a port multiplier */

/* arg1 from the kernel: root= (see kernel main.c parse_root). */
#define ROOT_GIVEN (1ull << 32)
/* The rest of arg1 (the kernel's main.c, start_ahci). */
#define ARG_INDEX(a)   ((unsigned)((a) >> 48) & 0xFF)  /* the n in sata<n> */
#define ARG_PORT(a)    ((uint32_t)((a) >> 40) & 0x1F)  /* our disk's port */
#define ARG_HAS_DISK   (1ull << 45)
#define ARG_DRIVES     (1ull << 46)                    /* we serve the CD/DVD drives */

#define FIS_H2D           0x27
#define ATA_IDENTIFY      0xEC
#define ATA_READ_DMA_EXT  0x25
#define ATA_WRITE_DMA_EXT 0x35
#define ATA_PACKET        0xA0
#define ATA_IDENTIFY_PACKET 0xA1

#define CD_SECTOR 2048
#define CD_PER    (CD_SECTOR / BLOCK_SIZE)     /* blocks in a disc's sector */

/* Our one control page, carved to meet AHCI's alignment. */
#define OFF_CLB  0x000          /* command list (1 KiB aligned) */
#define OFF_FIS  0x400          /* received FIS (256) */
#define OFF_CT   0x500          /* command table (128): header + PRDT */
#define CT_ACMD  0x40           /* the ATAPI command (the SCSI CDB) */
#define CT_PRDT  0x80           /* first PRDT entry inside the command table */
#define DATA_SIZE 8192          /* 4 KiB asked for can span three disc sectors */

#define SPIN_MS     200         /* waiting for a command: this long without sleeping */
#define ANSWER_MS   20000       /* a disk's or a drive's answer, at most */
#define RAW_MS      180000      /* burn's commands: closing a disc takes its time */

static volatile uint32_t *hba;          /* mapped controller registers */

/* One port in use: its control page (command list, received FIS, one
   command table). */
struct port {
    uint32_t n;
    uint64_t clb_phys, fis_phys, ct_phys;
    volatile uint8_t *clb_v, *ct_v;
    int dead;                   /* it does not stop: the controller may still use our memory */
};

/* The disk, and the data buffer every transfer goes through (one thing at
   a time). */
static struct port disk;
static int have_disk;
static uint64_t g_sectors;
static uint64_t g_buf_phys;
static volatile uint8_t *g_buf_v;

/* The drives. */
static struct cd {
    struct port p;
    struct ahci_drive pub;      /* what AHCI_LIST shows */
    int64_t hands_off;          /* BLOCK_SCSI's time (ns): no polling until 15 s after */
} cds[AHCI_DRIVES];

#define HANDS_OFF_NS (15LL * 1000000000LL)
static int ncds;

static volatile uint32_t *preg(uint32_t port, uint32_t off)
{
    return &hba[(0x100 + port * 0x80 + off) / 4];
}

static int64_t in_ms(uint32_t ms)
{
    return sys_clock() + (int64_t)ms * 1000000;
}

/* Wait (at most ms) until none of `bits` is set in the port's register.
   (A sleep of 1 ms takes a timer tick or two, so the clock counts.) */
static int port_clears(const struct port *p, uint32_t reg, uint32_t bits, uint32_t ms)
{
    for (int64_t end = in_ms(ms); *preg(p->n, reg) & bits; sys_sleep(1))
        if (sys_clock() > end)
            return -1;
    return 0;
}

/* Stop the port: first commands, then received FISes. After this the
   controller does not touch our memory any more; -1: it may. */
static int port_stop(const struct port *p)
{
    volatile uint32_t *cmd = preg(p->n, PX_CMD);
    *cmd &= ~CMD_ST;
    if (port_clears(p, PX_CMD, CMD_CR, 500) < 0)
        return -1;
    *cmd &= ~CMD_FRE;
    return port_clears(p, PX_CMD, CMD_FR, 500);
}

static void port_start(const struct port *p)
{
    volatile uint32_t *cmd = preg(p->n, PX_CMD);
    port_stop(p);

    *preg(p->n, PX_CLB)  = (uint32_t)p->clb_phys;
    *preg(p->n, PX_CLBU) = (uint32_t)(p->clb_phys >> 32);
    *preg(p->n, PX_FB)   = (uint32_t)p->fis_phys;
    *preg(p->n, PX_FBU)  = (uint32_t)(p->fis_phys >> 32);
    *preg(p->n, PX_SERR) = 0xFFFFFFFF;
    *preg(p->n, PX_IS)   = 0xFFFFFFFF;

    *cmd |= CMD_FRE;
    *cmd |= CMD_ST;
}

/* COMRESET: the link to the device starts over, and the device with it (the
   way out when a command never ends, AHCI 1.3.1, 10.4.2). 0 when it is
   there again and ready. */
static int port_comreset(const struct port *p)
{
    volatile uint32_t *sctl = preg(p->n, PX_SCTL);
    *sctl = (*sctl & ~0xFu) | 1;            /* DET 1, for 1 ms at least */
    sys_sleep(2);
    *sctl &= ~0xFu;
    for (int64_t end = in_ms(2000); (*preg(p->n, PX_SSTS) & 0xF) != 3; sys_sleep(1))
        if (sys_clock() > end)
            return -1;                      /* nothing there any more */
    *preg(p->n, PX_SERR) = 0xFFFFFFFF;
    return port_clears(p, PX_TFD, TFD_BSY | TFD_DRQ, 15000);    /* (a disk may spin up) */
}

/* After an error the port stops taking commands (the task file holds the
   error) until it is stopped and started again. A command that never ended
   must be gone before our buffer is used again: so if the port does not
   stop, or the device stays busy, the link is reset. If that does not help
   either, the port is given up: its requests fail from then on. */
static void port_recover(struct port *p)
{
    volatile uint32_t *cmd = preg(p->n, PX_CMD);
    *cmd &= ~CMD_ST;
    int stopped = port_clears(p, PX_CMD, CMD_CR, 500) == 0;
    if (!stopped || (*preg(p->n, PX_TFD) & (TFD_BSY | TFD_DRQ))) {
        int back = port_comreset(p);
        rat_printf("ahcid: port %u: reset; the device %s\n", p->n,
                   back < 0 ? "does not come back" : "is ready again");
        if (port_clears(p, PX_CMD, CMD_CR, 500) < 0) {
            rat_printf("ahcid: port %u does not stop: not used any more\n", p->n);
            p->dead = 1;
            return;
        }
    }
    *preg(p->n, PX_SERR) = 0xFFFFFFFF;
    *preg(p->n, PX_IS)   = 0xFFFFFFFF;
    *cmd |= CMD_ST;
}

/* Run one command on slot 0 and poll for completion, at most ms. Commands
   finish in microseconds, so we spin on the register rather than sleep (a
   sleep per command would make a bulk copy crawl), for SPIN_MS; a drive
   spinning a disc up takes seconds: those are slept through. On an error
   the port is started again; the task file's error byte stays in *err.
   0, -1 (an error), -2 (no answer). */
static int run_slot0(struct port *p, uint8_t *err, uint32_t ms)
{
    if (err)
        *err = 0;
    if (p->dead)
        return -2;
    if (port_clears(p, PX_TFD, TFD_BSY | TFD_DRQ, 10000) < 0) {
        port_recover(p);                    /* (it resets the link) */
        if (p->dead || (*preg(p->n, PX_TFD) & (TFD_BSY | TFD_DRQ)))
            return -2;
    }
    *preg(p->n, PX_IS) = 0xFFFFFFFF;
    *preg(p->n, PX_CI) = 1u;
    int64_t spin = in_ms(SPIN_MS), end = in_ms(ms);
    for (uint32_t i = 1; ; i++) {
        if (!(*preg(p->n, PX_CI) & 1u) || (*preg(p->n, PX_IS) & IS_TFES)) {
            uint32_t tfd = *preg(p->n, PX_TFD);
            if ((*preg(p->n, PX_IS) & IS_TFES) || (tfd & TFD_ERR)) {
                if (err)
                    *err = (uint8_t)(tfd >> 8);
                port_recover(p);
                return -1;
            }
            return 0;
        }
        if (i % 64)
            continue;
        int64_t now = sys_clock();
        if (now > end) {
            rat_printf("ahcid: port %u: no answer in %u s\n", p->n, ms / 1000);
            port_recover(p);
            return -2;
        }
        if (now > spin)
            sys_sleep(1);
    }
}

/* Set up command header slot 0 and the PRDT for a `bytes`-long transfer
   (none for 0). */
static void setup_slot0(const struct port *p, int write, int atapi, uint32_t bytes)
{
    volatile uint32_t *hdr = (volatile uint32_t *)p->clb_v;
    hdr[0] = 5 | (atapi ? (1u << 5) : 0) | (write ? (1u << 6) : 0) |
             ((bytes ? 1u : 0u) << 16);          /* CFL=5, A, W, PRDTL */
    hdr[1] = 0;
    hdr[2] = (uint32_t)p->ct_phys;
    hdr[3] = (uint32_t)(p->ct_phys >> 32);

    volatile uint32_t *prdt = (volatile uint32_t *)(p->ct_v + CT_PRDT);
    prdt[0] = (uint32_t)g_buf_phys;
    prdt[1] = (uint32_t)(g_buf_phys >> 32);
    prdt[2] = 0;
    prdt[3] = bytes ? bytes - 1 : 0;        /* DBC = byte count - 1 */

    volatile uint8_t *cfis = p->ct_v;
    for (int i = 0; i < 64; i++)
        cfis[i] = 0;
    cfis[0] = FIS_H2D;
    cfis[1] = 0x80;                          /* C = 1: command */
}

static int identify(struct port *p, int atapi)
{
    setup_slot0(p, 0, 0, 512);
    p->ct_v[2] = atapi ? ATA_IDENTIFY_PACKET : ATA_IDENTIFY;
    return run_slot0(p, NULL, ANSWER_MS);
}

/* The model string of an IDENTIFY in g_buf. */
static void model_of(char model[41])
{
    volatile uint16_t *id = (volatile uint16_t *)g_buf_v;
    for (int i = 0; i < 20; i++) {
        uint16_t w = id[27 + i];
        model[i * 2]     = (char)(w >> 8);
        model[i * 2 + 1] = (char)(w & 0xFF);
    }
    model[40] = '\0';
    for (int i = 39; i >= 0 && model[i] == ' '; i--)
        model[i] = '\0';
}

/* Read or write `count` 512-byte sectors starting at `lba`, through g_buf. */
static int rw_sectors(uint64_t lba, uint32_t count, int write)
{
    if (disk.dead)
        return -1;
    setup_slot0(&disk, write, 0, count * BLOCK_SIZE);
    volatile uint8_t *cfis = disk.ct_v;
    cfis[2] = write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT;
    cfis[4] = (uint8_t)lba;
    cfis[5] = (uint8_t)(lba >> 8);
    cfis[6] = (uint8_t)(lba >> 16);
    cfis[7] = 0x40;                          /* LBA mode */
    cfis[8] = (uint8_t)(lba >> 24);
    cfis[9] = (uint8_t)(lba >> 32);
    cfis[10] = (uint8_t)(lba >> 40);
    cfis[12] = (uint8_t)count;
    cfis[13] = (uint8_t)(count >> 8);
    return run_slot0(&disk, NULL, ANSWER_MS);
}

/* ---- the drives: SCSI commands in a PACKET command ---- */

/* One SCSI command; `in` bytes come back into g_buf. 0, or -1 with the
   sense key and code (REQUEST SENSE) in *key, *asc. */
static int packet(struct cd *c, const uint8_t *cdb, uint32_t in, uint8_t *key, uint8_t *asc)
{
    *key = 0;
    *asc = 0;
    if (c->p.dead)
        return -1;
    setup_slot0(&c->p, 0, 1, in);
    volatile uint8_t *cfis = c->p.ct_v;
    cfis[2] = ATA_PACKET;
    cfis[3] = in ? 1 : 0;                    /* features: DMA */
    cfis[5] = 0x00;                          /* byte count limit (PIO only) */
    cfis[6] = 0x80;
    for (int i = 0; i < 16; i++)
        c->p.ct_v[CT_ACMD + i] = i < 12 ? cdb[i] : 0;
    uint8_t err;
    if (run_slot0(&c->p, &err, ANSWER_MS) == 0)
        return 0;
    *key = err >> 4;
    /* The sense data: its additional code tells "no disc" from "the disc
       is still spinning up". */
    uint8_t rs[12] = { 0x03, 0, 0, 0, 18, 0 };
    setup_slot0(&c->p, 0, 1, 18);
    cfis[2] = ATA_PACKET;
    cfis[3] = 1;
    cfis[6] = 0x80;
    for (int i = 0; i < 16; i++)
        c->p.ct_v[CT_ACMD + i] = i < 12 ? rs[i] : 0;
    if (run_slot0(&c->p, &err, ANSWER_MS) == 0) {
        *key = g_buf_v[2] & 0x0F;
        *asc = g_buf_v[12];
    }
    return -1;
}

/* BLOCK_SCSI: a caller's command, its data in or out of g_buf (written
   there first for OUT). The sense, with its qualifier, in res. 0, or
   RAT_EIO if the port had to be reset without an answer. */
static int64_t packet_raw(struct cd *c, const struct block_scsi *s, const uint8_t *out,
                          struct block_scsi_result *res)
{
    memset(res, 0, sizeof *res);
    int write = s->dir == BLOCK_SCSI_OUT;
    uint32_t len = s->dir == BLOCK_SCSI_NONE ? 0 : s->len;
    if (c->p.dead)
        return RAT_EIO;
    if (write)
        memcpy((void *)g_buf_v, out, len);
    setup_slot0(&c->p, write, 1, len);
    volatile uint8_t *cfis = c->p.ct_v;
    cfis[2] = ATA_PACKET;
    cfis[3] = len ? 1 : 0;                   /* features: DMA */
    cfis[6] = 0x80;
    for (int i = 0; i < 16; i++)
        c->p.ct_v[CT_ACMD + i] = i < 12 ? s->cdb[i] : 0;
    uint8_t err;
    int r = run_slot0(&c->p, &err, RAW_MS);
    if (r == 0) {
        /* PRDBC, what the controller moved: a drive may send less. */
        uint32_t moved = ((volatile uint32_t *)c->p.clb_v)[1];
        res->len = s->dir != BLOCK_SCSI_IN ? 0 : moved < len ? moved : len;
        return 0;
    }
    if (r == -2)
        return RAT_EIO;                     /* no answer */
    res->status = 2;                        /* check condition: what REQUEST SENSE says */
    res->key = err >> 4;
    uint8_t rs[12] = { 0x03, 0, 0, 0, 18, 0 };
    setup_slot0(&c->p, 0, 1, 18);
    cfis[2] = ATA_PACKET;
    cfis[3] = 1;
    cfis[6] = 0x80;
    for (int i = 0; i < 16; i++)
        c->p.ct_v[CT_ACMD + i] = i < 12 ? rs[i] : 0;
    if (run_slot0(&c->p, &err, ANSWER_MS) == 0) {
        res->key = g_buf_v[2] & 0x0F;
        res->asc = g_buf_v[12];
        res->ascq = g_buf_v[13];
    }
    return 0;
}

/* The disc is gone, or another came: what was in is forgotten. */
static void medium_changed(struct cd *c)
{
    c->pub.blocks = 0;
    c->pub.medium++;
}

/* Is a disc in? TEST UNIT READY, and READ CAPACITY for a disc not seen
   yet. Keeps pub.blocks and pub.medium up to date. */
static void check_disc(struct cd *c)
{
    if (c->hands_off && sys_clock() - c->hands_off < HANDS_OFF_NS)
        return;                             /* burn is at it: as it was */
    for (int t = 0; t < 3; t++) {
        uint8_t tur[12] = { 0 }, key, asc;
        if (packet(c, tur, 0, &key, &asc) == 0) {
            if (c->pub.blocks)
                return;
            uint8_t rc[12] = { 0x25 };
            if (packet(c, rc, 8, &key, &asc) < 0)
                return;
            uint32_t last = (uint32_t)g_buf_v[0] << 24 | (uint32_t)g_buf_v[1] << 16 |
                            (uint32_t)g_buf_v[2] << 8 | g_buf_v[3];
            c->pub.blocks = ((uint64_t)last + 1) * CD_PER;
            c->pub.medium++;
            rat_printf("ahcid: '%s': a disc of %lu MiB\n", c->pub.model, c->pub.blocks / 2048);
            return;
        }
        if (key == 6) {                     /* unit attention: changed, or a reset */
            if (c->pub.blocks)
                medium_changed(c);
            continue;                       /* and ask again */
        }
        if (c->pub.blocks)                  /* not ready: taken out, or no disc */
            medium_changed(c);
        return;
    }
}

/* Read n disc sectors from lba into g_buf. 0 or RAT_E*. */
static int64_t cd_read(struct cd *c, uint32_t lba, uint32_t n)
{
    uint8_t cdb[12] = { 0x28, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                        (uint8_t)lba, 0, (uint8_t)(n >> 8), (uint8_t)n, 0, 0, 0 };
    uint8_t key, asc;
    if (packet(c, cdb, n * CD_SECTOR, &key, &asc) == 0)
        return ((volatile uint32_t *)c->p.clb_v)[1] == n * CD_SECTOR ? 0 : RAT_EIO;
    if (key == 6 || key == 2) {             /* the disc changed or went */
        medium_changed(c);
        return RAT_ENOENT;
    }
    return RAT_EIO;
}

static void cd_eject(struct cd *c)
{
    uint8_t unlock[12] = { 0x1E };          /* PREVENT ALLOW MEDIUM REMOVAL: allow */
    uint8_t stop[12] = { 0x1B, 0, 0, 0, 0x02, 0 };     /* START STOP UNIT: LoEj */
    uint8_t key, asc;
    packet(c, unlock, 0, &key, &asc);
    if (packet(c, stop, 0, &key, &asc) < 0)
        rat_printf("ahcid: '%s': the tray did not open (sense %x/%x)\n", c->pub.model, key, asc);
    medium_changed(c);
}

/* ---- block protocol server (same as blockd serves for the RAM drive) ---- */

static uint8_t request_buf[sizeof(struct ahci_request) + BLOCK_SCSI_CALL_MAX];
static uint8_t reply_buf[sizeof(struct ahci_list_reply) + BLOCK_SCSI_REPLY_MAX];

static int range_ok(uint64_t first, uint32_t count)
{
    return count >= 1 && count <= BLOCK_MAX_PER_REQUEST &&
           first < g_sectors && count <= g_sectors - first;
}

static uint64_t owner;                  /* the client that claimed the disk; 0: none */

static uint64_t handle(uint64_t client, const struct block_request *rq, uint64_t len,
                       struct block_reply *rp)
{
    rp->status = 0;
    rp->block_count = g_sectors;
    if (len < sizeof(*rq) || !have_disk) {
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }

    uint64_t bytes = (uint64_t)rq->count * BLOCK_SIZE;
    switch (rq->op) {
    case BLOCK_INFO:
        return sizeof(*rp);

    case BLOCK_CLAIM:
        if (owner && owner != client)
            rp->status = RAT_EBUSY;
        else if (sys_watch(client) < 0)
            rp->status = RAT_EINVAL;        /* we would not hear of its end */
        else
            owner = client;
        return sizeof(*rp);
    case BLOCK_RELEASE:
        if (owner && owner != client)
            rp->status = RAT_EPERM;
        else
            owner = 0;
        return sizeof(*rp);

    case BLOCK_READ:
        if (!range_ok(rq->first, rq->count)) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        if (rw_sectors(rq->first, rq->count, 0) < 0) {
            rp->status = RAT_EIO;
            return sizeof(*rp);
        }
        memcpy(rp + 1, (const void *)g_buf_v, bytes);
        return sizeof(*rp) + bytes;

    case BLOCK_WRITE:
        if (!range_ok(rq->first, rq->count) || len < sizeof(*rq) + bytes) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        if (owner && owner != client) {
            rp->status = RAT_EBUSY;
            return sizeof(*rp);
        }
        if (!disk.dead)
            memcpy((void *)g_buf_v, rq + 1, bytes);
        if (rw_sectors(rq->first, rq->count, 1) < 0) {
            rp->status = RAT_EIO;
            return sizeof(*rp);
        }
        return sizeof(*rp);

    default:
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
}

/* A block request for a drive: 512-byte blocks out of its 2048-byte
   sectors. Read-only. */
static uint64_t cd_block(struct cd *c, const struct block_request *rq, uint64_t len,
                         struct block_reply *rp)
{
    rp->status = 0;
    if (len < sizeof *rq) {
        rp->status = RAT_EINVAL;
        return sizeof *rp;
    }
    if (rq->op == BLOCK_INFO) {
        check_disc(c);
        rp->block_count = c->pub.blocks;
        return sizeof *rp;
    }
    rp->block_count = c->pub.blocks;
    if (rq->op == BLOCK_WRITE) {
        rp->status = RAT_EROFS;
        return sizeof *rp;
    }
    if (rq->op == BLOCK_SCSI) {
        const struct block_scsi *s = (const struct block_scsi *)(rq + 1);
        struct block_scsi_result *res = (struct block_scsi_result *)(rp + 1);
        if (len < sizeof *rq + sizeof *s || s->dir > BLOCK_SCSI_OUT ||
            (s->dir != BLOCK_SCSI_NONE && (!s->len || s->len > BLOCK_SCSI_DATA_MAX)) ||
            (s->dir == BLOCK_SCSI_OUT && len < sizeof *rq + sizeof *s + s->len)) {
            rp->status = RAT_EINVAL;
            return sizeof *rp;
        }
        c->hands_off = sys_clock();
        rp->status = packet_raw(c, s, (const uint8_t *)(s + 1), res);
        if (rp->status < 0)
            return sizeof *rp;
        memcpy(res + 1, (const void *)g_buf_v, res->len);
        return sizeof *rp + sizeof *res + res->len;
    }
    if (rq->op != BLOCK_READ) {
        rp->status = RAT_EINVAL;
        return sizeof *rp;
    }
    if (!c->pub.blocks) {
        rp->status = RAT_EIO;               /* no disc */
        return sizeof *rp;
    }
    if (rq->count < 1 || rq->count > BLOCK_MAX_PER_REQUEST || rq->first >= c->pub.blocks ||
        rq->count > c->pub.blocks - rq->first) {
        rp->status = RAT_EINVAL;
        return sizeof *rp;
    }
    uint64_t s0 = rq->first / CD_PER, s1 = (rq->first + rq->count + CD_PER - 1) / CD_PER;
    int64_t r = cd_read(c, (uint32_t)s0, (uint32_t)(s1 - s0));
    if (r < 0) {
        rp->status = r;
        return sizeof *rp;
    }
    uint64_t off = (rq->first % CD_PER) * BLOCK_SIZE, bytes = (uint64_t)rq->count * BLOCK_SIZE;
    memcpy(rp + 1, (const void *)(g_buf_v + off), bytes);
    return sizeof *rp + bytes;
}

/* A request on "ahci". */
static uint64_t ahci_call(uint32_t uid, const uint8_t *call, uint64_t len)
{
    const struct ahci_request *rq = (const struct ahci_request *)call;
    struct block_reply *rp = (struct block_reply *)reply_buf;
    memset(rp, 0, sizeof *rp);
    if (rq->op == AHCI_LIST) {
        struct ahci_list_reply *l = (struct ahci_list_reply *)reply_buf;
        memset(l, 0, sizeof *l);
        for (int i = 0; i < ncds; i++) {
            check_disc(&cds[i]);
            l->drives[i] = cds[i].pub;
        }
        return sizeof *l;
    }
    if (uid != 0) {
        rp->status = RAT_EPERM;
        return sizeof *rp;
    }
    if (rq->drive >= (uint32_t)ncds) {
        rp->status = RAT_ENOENT;
        return sizeof *rp;
    }
    struct cd *c = &cds[rq->drive];
    if (rq->op == AHCI_EJECT) {
        cd_eject(c);
        return sizeof *rp;
    }
    if (rq->op == AHCI_IO)
        return cd_block(c, (const struct block_request *)(call + sizeof *rq), len - sizeof *rq,
                        rp);
    rp->status = RAT_EINVAL;
    return sizeof *rp;
}

/* A control page for port n, started. */
static int port_setup(struct port *p, uint32_t n)
{
    struct rat_dma ctl;
    if (sys_dma_alloc(4096, &ctl) < 0)
        return -1;
    p->n = n;
    p->clb_phys = ctl.paddr + OFF_CLB;
    p->fis_phys = ctl.paddr + OFF_FIS;
    p->ct_phys = ctl.paddr + OFF_CT;
    p->clb_v = (volatile uint8_t *)ctl.vaddr + OFF_CLB;
    p->ct_v = (volatile uint8_t *)ctl.vaddr + OFF_CT;
    port_start(p);
    return 0;
}

int main(uint64_t abar_vbase, uint64_t root)
{
    hba = (volatile uint32_t *)abar_vbase;
    hba[HBA_GHC / 4] |= GHC_AE;

    struct rat_dma data;
    if (sys_dma_alloc(DATA_SIZE, &data) < 0) {
        print("ahcid: dma_alloc failed\n");
        return 1;
    }
    g_buf_v = (volatile uint8_t *)data.vaddr;
    g_buf_phys = data.paddr;

    /* The ports with a device present (DET = 3): our disk, on the port the
       kernel named, and, if ours to serve, the CD/DVD drives; not an
       enclosure or a port multiplier. */
    uint32_t pi = hba[HBA_PI / 4];
    for (uint32_t p = 0; p < 32; p++) {
        if (!(pi & (1u << p)) || (*preg(p, PX_SSTS) & 0xF) != 3)
            continue;
        uint32_t sig = *preg(p, PX_SIG);
        if (sig == SIG_SEMB || sig == SIG_PM)
            continue;
        if (sig == SIG_ATAPI) {
            if (!(root & ARG_DRIVES))
                continue;
            if (ncds == AHCI_DRIVES)
                continue;
            struct cd *c = &cds[ncds];
            if (port_setup(&c->p, p) < 0)
                continue;
            *preg(p, PX_CMD) |= CMD_ATAPI;
            if (identify(&c->p, 1) < 0) {
                rat_printf("ahcid: port %u: a CD/DVD drive that does not identify itself\n", p);
                port_stop(&c->p);
                continue;
            }
            c->pub.present = 1;
            c->pub.port = (uint8_t)p;
            model_of(c->pub.model);
            rat_printf("ahcid: port %u: '%s', a CD/DVD drive (drive %d)\n", p, c->pub.model,
                       ncds);
            ncds++;
            continue;
        }
        if (!(root & ARG_HAS_DISK) || p != ARG_PORT(root) || have_disk ||
            port_setup(&disk, p) < 0)
            continue;
        if (identify(&disk, 0) < 0) {
            print("ahcid: IDENTIFY failed\n");
            port_stop(&disk);
            continue;
        }
        volatile uint16_t *id = (volatile uint16_t *)g_buf_v;
        char model[41];
        model_of(model);
        g_sectors = (uint64_t)id[100] | ((uint64_t)id[101] << 16)
                  | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
        if (g_sectors == 0)
            g_sectors = (uint32_t)id[60] | ((uint32_t)id[61] << 16);
        /* Word 106: bit 14 set and 15 clear, it is valid; bit 12, a logical
           sector is not 256 words long but as words 117-118 say. Its LBAs
           would then count other sectors than ours. */
        uint32_t words = 256;
        if ((id[106] & 0xD000) == 0x5000)
            words = (uint32_t)id[117] | (uint32_t)id[118] << 16;
        if (words != 256) {
            rat_printf("ahcid: port %u: '%s' has sectors of %u bytes: not served (only 512)\n",
                       p, model, words * 2);
            port_stop(&disk);
            continue;
        }
        rat_printf("ahcid: port %u: '%s', %lu sectors (%lu MiB)\n",
                   p, model, g_sectors, g_sectors / 2048);
        have_disk = 1;
    }
    if (!have_disk && !ncds) {
        print("ahcid: no SATA disk or drive found on any port\n");
        return 1;
    }

    if ((root & ARG_DRIVES) && sys_register(AHCI_NAME) < 0) {
        print("ahcid: cannot register the name 'ahci'\n");
        return 1;
    }
    if (have_disk) {
        /* Is it the system's disk? With root=, only if its MBR carries that
           signature (never 0: root=ram, or a blank disk); without, sata0
           is. */
        char name[8];
        rat_snprintf(name, sizeof name, "sata%u", ARG_INDEX(root));
        int system_disk = ARG_INDEX(root) == 0;
        if (root & ROOT_GIVEN) {
            uint32_t sig = 0;
            if (rw_sectors(0, 1, 0) == 0)
                sig = (uint32_t)g_buf_v[440] | (uint32_t)g_buf_v[441] << 8 |
                      (uint32_t)g_buf_v[442] << 16 | (uint32_t)g_buf_v[443] << 24;
            system_disk = sig && sig == (uint32_t)root;
        }
        if (sys_register(name) < 0) {
            rat_printf("ahcid: cannot register the name '%s'\n", name);
            port_stop(&disk);
            return 1;
        }
        if (system_disk && sys_register("disk") < 0) {
            rat_printf("ahcid: 'disk' is another driver's already; serving '%s' only\n", name);
            system_disk = 0;
        }
        rat_printf("ahcid: serving '%s'%s (%lu blocks)\n", name,
                   system_disk ? " as 'disk'" : "", g_sectors);
    }

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request_buf, sizeof(request_buf), &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            /* The owner ended: the disk is free to claim. Only the
               kernel's word counts. */
            struct rat_message msg;
            uint64_t pid;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                memcpy(&pid, msg.data, sizeof pid);
                if (pid == owner)
                    owner = 0;
            }
            continue;
        }
        if (client < 0)
            continue;
        if (len > sizeof request_buf) {         /* cut short: refused */
            struct block_reply no = { .status = RAT_EINVAL };
            sys_reply((uint64_t)client, &no, sizeof no);
            continue;
        }
        uint32_t op;
        memcpy(&op, request_buf, sizeof op);
        if (len >= sizeof(struct ahci_request) && (op >> 16) == (AHCI_LIST >> 16)) {
            uint64_t out = ahci_call(uid, request_buf, len);
            sys_reply((uint64_t)client, reply_buf, out);
            continue;
        }
        if (block_refused(uid, request_buf, len)) {
            struct block_reply no = { .status = RAT_EPERM };
            sys_reply((uint64_t)client, &no, sizeof no);
            continue;
        }
        uint64_t out = handle((uint64_t)client, (const struct block_request *)request_buf,
                              len, (struct block_reply *)reply_buf);
        sys_reply((uint64_t)client, reply_buf, out);
    }
}
