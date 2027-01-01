/*
 * nvmed - the NVMe disk driver: the first namespace of one NVMe controller
 * (the kernel starts one nvmed per controller), served as the block device
 * "nvme<n>" (n from arg1, in the order found) and "disk", if it is the
 * system's, with the same block protocol as ahcid (rat/block.h).
 *
 * The kernel finds the controller on the PCI bus, turns on its memory
 * space and bus mastering, and maps its registers (BAR0, the doorbells
 * included) at regs_vbase before starting us: main(regs_vbase, root).
 *
 * NVMe in brief: the host and the controller share queues in memory. A
 * submission queue (SQ) holds 64-byte commands the host writes; the host
 * then writes the new tail to the queue's doorbell register. The
 * controller answers in a completion queue (CQ) of 16-byte entries, whose
 * phase bit flips each time round the queue, so a new entry can be told
 * from an old one without a register read. Queue 0 is the admin queue
 * (identify, create the I/O queues); we make one I/O queue pair, 1.
 *
 * We poll the completion queue, as ahcid polls its port: interrupts are
 * masked (the kernel has the legacy PIC only, and one request runs at a
 * time anyway).
 *
 * Data goes through one 8 KiB buffer, two pages: PRP1 the first, PRP2 the
 * second, which covers any request (8 sectors) at any namespace block size
 * up to 4 KiB. A namespace with blocks bigger than 512 bytes is still
 * served in 512-byte blocks: a write that covers part of one of its blocks
 * reads that block first (read-modify-write). With a volatile write cache
 * (VWC), every write is followed by FLUSH: what a write returned for is on
 * the disk, as the block protocol promises.
 *
 * Which disk is "disk": as ahcid (root= in the kernel command line, the
 * MBR signature; without it, sata0, or nvme0 if there is no SATA disk:
 * the kernel starts the ahcids first).
 */

#include "rat.h"
#include <rat/block.h>

/* Controller registers (bytes). */
#define REG_CAP    0x00         /* 64-bit: capabilities */
#define REG_INTMS  0x0C         /* interrupt mask set */
#define REG_CC     0x14         /* controller configuration */
#define REG_CSTS   0x1C         /* controller status */
#define REG_AQA    0x24         /* admin queue sizes */
#define REG_ASQ    0x28         /* 64-bit: admin SQ base */
#define REG_ACQ    0x30         /* 64-bit: admin CQ base */
#define REG_DBS    0x1000       /* the doorbells */

#define CC_EN      (1u << 0)
#define CC_IOSQES  (6u << 16)   /* SQ entries 2^6 = 64 bytes */
#define CC_IOCQES  (4u << 20)   /* CQ entries 2^4 = 16 bytes */
#define CSTS_RDY   (1u << 0)
#define CSTS_CFS   (1u << 1)    /* controller fatal status */

/* Commands. */
#define ADM_CREATE_SQ 0x01
#define ADM_CREATE_CQ 0x05
#define ADM_IDENTIFY  0x06
#define NVM_FLUSH     0x00
#define NVM_WRITE     0x01
#define NVM_READ      0x02

#define QSIZE      16           /* entries per queue (if the controller allows) */
#define PAGE       4096
#define NSID       1
#define ANSWER_MS  30000        /* a command's answer, at most */

static volatile uint8_t *regs;
static uint32_t db_stride;      /* bytes between doorbells */
static uint32_t qsize;

struct queue {
    uint16_t id;
    volatile uint32_t *sq;      /* QSIZE x 16 dwords */
    volatile uint32_t *cq;      /* QSIZE x 4 dwords */
    uint64_t sq_phys, cq_phys;
    uint16_t tail, head;
    uint8_t phase;
    uint16_t cid;
};
static struct queue admin, io;

static volatile uint8_t *buf;   /* the data buffer: 2 pages */
static uint64_t buf_phys;

static uint32_t lbads;          /* log2 of the namespace's block size */
static uint32_t per_block;      /* 512-byte sectors per namespace block */
static uint64_t g_sectors;      /* the disk in 512-byte sectors */
static int dead;                /* it does not reset: it may still use our memory */
static uint32_t ready_ms;       /* how long it may take to start or stop */
static int vwc;                 /* volatile write cache: FLUSH after writes */

static uint32_t rd32(uint32_t off) { return *(volatile uint32_t *)(regs + off); }
static void wr32(uint32_t off, uint32_t v) { *(volatile uint32_t *)(regs + off) = v; }
static uint64_t rd64(uint32_t off) { return rd32(off) | (uint64_t)rd32(off + 4) << 32; }
static void wr64(uint32_t off, uint64_t v)
{
    wr32(off, (uint32_t)v);
    wr32(off + 4, (uint32_t)(v >> 32));
}

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

/* Wait for CSTS.RDY to be `want`, at most ms milliseconds. */
static int wait_ready(uint32_t want, uint32_t ms)
{
    for (int64_t end = sys_clock() + (int64_t)ms * 1000000; sys_clock() <= end; sys_sleep(1)) {
        uint32_t s = rd32(REG_CSTS);
        if (s == 0xFFFFFFFFu)
            return -1;          /* the device is gone */
        if ((s & CSTS_RDY) == want)
            return 0;
    }
    return -1;
}

/* ---- queues ---- */

/* Submit cmd (16 dwords; the command id is filled in) on q and wait for its
   completion: the status field (0 = success), or -1 on a time-out: the
   command may then still be running, and nothing more may be asked, nor
   its buffer used, before restart(). *result gets completion dword 0. */
static int run(struct queue *q, uint32_t cmd[16], uint32_t *result)
{
    uint16_t cid = q->cid++;
    cmd[0] = (cmd[0] & 0xFFFF) | (uint32_t)cid << 16;
    volatile uint32_t *slot = q->sq + q->tail * 16;
    for (int i = 0; i < 16; i++)
        slot[i] = cmd[i];
    q->tail = (uint16_t)((q->tail + 1) % qsize);
    barrier();
    wr32(REG_DBS + (2u * q->id) * db_stride, q->tail);

    int64_t end = 0;
    for (uint32_t spins = 0; ; spins++) {
        volatile uint32_t *e = q->cq + q->head * 4;
        uint32_t dw3 = e[3];
        if (((dw3 >> 16) & 1) == q->phase) {
            barrier();
            if (result)
                *result = e[0];
            uint16_t status = (uint16_t)(dw3 >> 17);
            uint16_t got = (uint16_t)dw3;
            q->head = (uint16_t)((q->head + 1) % qsize);
            if (q->head == 0)
                q->phase ^= 1;
            wr32(REG_DBS + (2u * q->id + 1) * db_stride, q->head);
            if (got != cid)
                return -1;      /* not ours: one at a time, so it cannot be */
            return status;
        }
        if (spins > 200000) {
            int64_t now = sys_clock();
            if (!end)
                end = now + (int64_t)ANSWER_MS * 1000000;
            if (now > end || (rd32(REG_CSTS) & CSTS_CFS))   /* (all ones: it is gone) */
                return -1;
            sys_sleep(1);
        }
    }
}

/* Empty, as the controller takes it to be after a reset. */
static void clear_queue(struct queue *q)
{
    memset((void *)q->sq, 0, PAGE);
    memset((void *)q->cq, 0, PAGE);
    q->tail = q->head = 0;
    q->phase = 1;
    q->cid = 1;
}

static int alloc_queue(struct queue *q, uint16_t id)
{
    struct rat_dma s, c;
    if (sys_dma_alloc(PAGE, &s) < 0 || sys_dma_alloc(PAGE, &c) < 0)
        return -1;
    q->id = id;
    q->sq = (volatile uint32_t *)s.vaddr;
    q->cq = (volatile uint32_t *)c.vaddr;
    q->sq_phys = s.paddr;
    q->cq_phys = c.paddr;
    clear_queue(q);
    return 0;
}

/* Disable the controller: every command is over then, done or not. */
static int stop(void)
{
    if (rd32(REG_CC) & CC_EN)
        wr32(REG_CC, rd32(REG_CC) & ~CC_EN);
    return wait_ready(0, ready_ms);
}

/* Enable it, with its admin queue. */
static int enable(void)
{
    wr32(REG_INTMS, 0xFFFFFFFFu);                   /* we poll */
    wr32(REG_AQA, (qsize - 1) << 16 | (qsize - 1));
    wr64(REG_ASQ, admin.sq_phys);
    wr64(REG_ACQ, admin.cq_phys);
    wr32(REG_CC, CC_IOSQES | CC_IOCQES | CC_EN);    /* NVM set, 4 KiB pages */
    return wait_ready(1, ready_ms) < 0 || (rd32(REG_CSTS) & CSTS_CFS) ? -1 : 0;
}

/* The I/O queue pair: the completion queue first. */
static int create_io_queues(void)
{
    uint32_t cmd[16] = { ADM_CREATE_CQ };
    cmd[6] = (uint32_t)io.cq_phys;
    cmd[7] = (uint32_t)(io.cq_phys >> 32);
    cmd[10] = (qsize - 1) << 16 | io.id;
    cmd[11] = 1;                                    /* physically contiguous, no IRQ */
    if (run(&admin, cmd, NULL) != 0) {
        print("nvmed: cannot create the I/O completion queue\n");
        return -1;
    }
    uint32_t sq[16] = { ADM_CREATE_SQ };
    sq[6] = (uint32_t)io.sq_phys;
    sq[7] = (uint32_t)(io.sq_phys >> 32);
    sq[10] = (qsize - 1) << 16 | io.id;
    sq[11] = (uint32_t)io.id << 16 | 1;             /* its CQ; contiguous */
    if (run(&admin, sq, NULL) != 0) {
        print("nvmed: cannot create the I/O submission queue\n");
        return -1;
    }
    return 0;
}

/* A command got no answer. The controller starts over, for only then is that
   command surely gone and our buffer ours again; if it cannot, the disk is
   given up. 0: it works again. */
static int restart(void)
{
    print("nvmed: no answer: resetting the controller\n");
    if (stop() == 0) {
        clear_queue(&admin);
        clear_queue(&io);
        if (enable() == 0 && create_io_queues() == 0)
            return 0;
    }
    print("nvmed: the controller does not come back: the disk is not used any more\n");
    dead = 1;
    return -1;
}

static void prps(uint32_t cmd[16], uint64_t bytes)
{
    cmd[6] = (uint32_t)buf_phys;
    cmd[7] = (uint32_t)(buf_phys >> 32);
    if (bytes > PAGE) {
        cmd[8] = (uint32_t)(buf_phys + PAGE);
        cmd[9] = (uint32_t)((buf_phys + PAGE) >> 32);
    }
}

static int identify(uint32_t cns, uint32_t nsid)
{
    uint32_t cmd[16] = { ADM_IDENTIFY };
    cmd[1] = nsid;
    prps(cmd, PAGE);
    cmd[10] = cns;
    return run(&admin, cmd, NULL);
}

/* Namespace blocks [lba, lba + n) to or from buf, one try: 0, -1 (an
   error), -2 (no answer: restart()). */
static int ns_try(uint64_t lba, uint32_t n, int write)
{
    uint32_t cmd[16] = { write ? NVM_WRITE : NVM_READ };
    cmd[1] = NSID;
    prps(cmd, (uint64_t)n << lbads);
    cmd[10] = (uint32_t)lba;
    cmd[11] = (uint32_t)(lba >> 32);
    cmd[12] = n - 1;            /* 0-based */
    int r = run(&io, cmd, NULL);
    if (r == 0 && write && vwc) {
        uint32_t f[16] = { NVM_FLUSH };
        f[1] = NSID;
        r = run(&io, f, NULL);
    }
    return r < 0 ? -2 : r ? -1 : 0;
}

/* The same; once more after a reset (buf still holds what is written). */
static int ns_rw(uint64_t lba, uint32_t n, int write)
{
    for (int t = 0; t < 2 && !dead; t++) {
        int r = ns_try(lba, n, write);
        if (r != -2)
            return r;
        if (restart() < 0)
            break;
    }
    return -1;
}

/* 512-byte sectors [first, first + count), count <= 8, to or from data. */
static int rw_sectors(uint64_t first, uint32_t count, int write, void *data)
{
    if (dead)
        return -1;                              /* buf is not ours */
    uint64_t lba = first / per_block, last = (first + count - 1) / per_block;
    uint32_t n = (uint32_t)(last - lba + 1);
    uint64_t at = (first - lba * per_block) * BLOCK_SIZE;
    uint64_t bytes = (uint64_t)count * BLOCK_SIZE;
    int partial = at != 0 || bytes != ((uint64_t)n << lbads);
    if (!write) {
        if (ns_rw(lba, n, 0) < 0)
            return -1;
        memcpy(data, (const void *)(buf + at), bytes);
        return 0;
    }
    if (partial && ns_rw(lba, n, 0) < 0)        /* the rest of the blocks */
        return -1;
    memcpy((void *)(buf + at), data, bytes);
    return ns_rw(lba, n, 1);
}

/* ---- bring-up ---- */

static void text(char *out, const volatile uint8_t *in, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++)
        out[k++] = (char)in[i];
    while (k > 0 && out[k - 1] == ' ')
        k--;
    out[k] = '\0';
}

static uint32_t le32(const volatile uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int bring_up(void)
{
    uint64_t cap = rd64(REG_CAP);
    if (cap == ~0ull) {
        print("nvmed: the controller does not answer\n");
        return -1;
    }
    ready_ms = (uint32_t)((cap >> 24) & 0xFF) * 500 + 500;
    db_stride = 4u << ((cap >> 32) & 0xF);
    qsize = (uint32_t)(cap & 0xFFFF) + 1;
    if (qsize > QSIZE)
        qsize = QSIZE;
    if (!((cap >> 37) & 1)) {
        print("nvmed: the controller has no NVM command set\n");
        return -1;
    }
    if (((cap >> 48) & 0xF) != 0) {
        print("nvmed: the controller cannot use 4 KiB pages\n");
        return -1;
    }

    /* Reset: disable, set the admin queue up, enable. */
    if (stop() < 0) {
        print("nvmed: the controller does not stop\n");
        return -1;
    }
    if (alloc_queue(&admin, 0) < 0 || alloc_queue(&io, 1) < 0) {
        print("nvmed: dma_alloc failed\n");
        return -1;
    }
    struct rat_dma d;
    if (sys_dma_alloc(2 * PAGE, &d) < 0) {
        print("nvmed: dma_alloc failed\n");
        return -1;
    }
    buf = (volatile uint8_t *)d.vaddr;
    buf_phys = d.paddr;

    if (enable() < 0) {
        print("nvmed: the controller does not start\n");
        return -1;
    }

    /* Who it is. */
    if (identify(1, 0) != 0) {
        print("nvmed: IDENTIFY (controller) failed\n");
        return -1;
    }
    char model[41], serial[21];
    text(model, buf + 24, 40);
    text(serial, buf + 4, 20);
    uint32_t nn = le32(buf + 516);
    vwc = buf[525] & 1;
    if (nn < 1) {
        print("nvmed: the controller has no namespaces\n");
        return -1;
    }

    /* Namespace 1: its size and block size. */
    if (identify(0, NSID) != 0) {
        print("nvmed: IDENTIFY (namespace 1) failed\n");
        return -1;
    }
    uint64_t nsze = le32(buf) | (uint64_t)le32(buf + 4) << 32;
    uint32_t fmt = buf[26] & 0xF;
    uint32_t lbaf = le32(buf + 128 + 4 * fmt);
    lbads = (lbaf >> 16) & 0xFF;
    uint32_t ms = lbaf & 0xFFFF;
    if (lbads < 9 || lbads > 12 || ms != 0 || nsze == 0) {
        rat_printf("nvmed: namespace 1 has blocks of 2^%u bytes with %u bytes of metadata; "
                   "not served\n", lbads, ms);
        return -1;
    }
    per_block = 1u << (lbads - 9);
    g_sectors = nsze * per_block;

    if (create_io_queues() < 0)
        return -1;
    rat_printf("nvmed: '%s' (serial %s), namespace 1: %lu blocks of %u bytes (%lu MiB)%s\n",
               model, serial, nsze, 1u << lbads, g_sectors / 2048,
               vwc ? ", write cache: flushed after each write" : "");
    return 0;
}

/* ---- block protocol server (as ahcid) ---- */

static uint8_t request_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t reply_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint64_t owner;                  /* the client that claimed the disk; 0: none */

static int range_ok(uint64_t first, uint32_t count)
{
    return count >= 1 && count <= BLOCK_MAX_PER_REQUEST &&
           first < g_sectors && count <= g_sectors - first;
}

static uint64_t handle(uint64_t client, const struct block_request *rq, uint64_t len,
                       struct block_reply *rp)
{
    rp->status = 0;
    rp->block_count = g_sectors;
    if (len < sizeof(*rq)) {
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
            rp->status = RAT_EINVAL;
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
        if (rw_sectors(rq->first, rq->count, 0, rp + 1) < 0) {
            rp->status = RAT_EIO;
            return sizeof(*rp);
        }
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
        if (rw_sectors(rq->first, rq->count, 1, (void *)(rq + 1)) < 0)
            rp->status = RAT_EIO;
        return sizeof(*rp);
    default:
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
}

#define ROOT_GIVEN (1ull << 32)
#define ARG_INDEX(a) ((unsigned)((a) >> 48) & 0xFF)    /* the n in nvme<n> (main.c) */

int main(uint64_t regs_vbase, uint64_t root)
{
    regs = (volatile uint8_t *)regs_vbase;
    if (bring_up() < 0)
        return 1;

    /* The system's disk? As ahcid: root= names its MBR signature (never
       0); without root=, nvme0 has it, unless sata0 took it first. */
    int system_disk = ARG_INDEX(root) == 0;
    if (root & ROOT_GIVEN) {
        static uint8_t s0[BLOCK_SIZE];
        uint32_t sig = 0;
        if (rw_sectors(0, 1, 0, s0) == 0)
            sig = (uint32_t)s0[440] | (uint32_t)s0[441] << 8 | (uint32_t)s0[442] << 16 |
                  (uint32_t)s0[443] << 24;
        system_disk = sig && sig == (uint32_t)root;
    }
    char name[8];
    rat_snprintf(name, sizeof name, "nvme%u", ARG_INDEX(root));
    if (sys_register(name) < 0) {
        rat_printf("nvmed: cannot register the name '%s'\n", name);
        return 1;
    }
    if (system_disk && sys_register("disk") < 0)
        system_disk = 0;                /* another driver's (ahcid's) already */
    rat_printf("nvmed: serving '%s'%s (%lu blocks)\n", name, system_disk ? " as 'disk'" : "",
               g_sectors);

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request_buf, sizeof(request_buf), &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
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
