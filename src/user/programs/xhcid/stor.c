/*
 * stor.c - USB storage: Bulk-Only Transport and SCSI, for xhcid.
 *
 * A USB stick, disk or card reader is "mass storage" (class 8). Almost all
 * of them speak SCSI commands, carried by the Bulk-Only Transport (BOT):
 *
 *   1. the command: a 31-byte Command Block Wrapper (CBW) on the bulk OUT
 *      endpoint -- "USBC", a tag, how many bytes the data phase has and in
 *      which direction, the logical unit (LUN), the SCSI command (6 to 16
 *      bytes);
 *   2. the data, if any: on bulk IN (read) or bulk OUT (write);
 *   3. the status: a 13-byte Command Status Wrapper (CSW) on bulk IN --
 *      "USBS", the same tag, what was not moved, and 0 passed, 1 failed,
 *      2 phase error (the device lost track: reset recovery).
 *
 * A command that failed says why only when asked: REQUEST SENSE gives a
 * sense key (2 not ready, 3 medium error, 5 illegal request, 6 unit
 * attention: the medium changed or the device was reset) and an
 * additional code (ASC: 0x3A no medium, 0x28 a medium came, 0x04 becoming
 * ready).
 *
 * The SCSI commands used: INQUIRY (what it is), TEST UNIT READY, READ
 * CAPACITY (10, and 16 past 2 TiB), READ and WRITE (10, and 16 past 2^32
 * sectors), REQUEST SENSE.
 *
 * Devices with sectors bigger than our 512-byte blocks (4096, and 2048 on
 * CDs) are served in 512-byte blocks all the same: a read takes the whole
 * device sectors and hands out the part asked for; a write that does not
 * cover whole sectors reads them first and writes them back changed.
 *
 * A CD or DVD drive (type 5) stays while discs come and go: every two
 * seconds a TEST UNIT READY asks it (stor_tick). "Not ready, no medium"
 * after a disc means it was taken out; ready, or "unit attention, medium
 * changed", means one came: its size is read, and `medium` counts the
 * change, so usbstor serves the new disc anew. A read that meets "medium
 * changed" fails (the disc is not the one the filesystem knows) and counts
 * the change too.
 *
 * A card reader's slot, or a disk, that says "medium may have changed" holds
 * another card now: what is mounted must never be written to it. The unit gets
 * a new id, as if one had been pulled out and another plugged in, so
 * requests for the old one fail and usbstor serves the new one.
 *
 * A disk may keep writes in a cache of its own. It is told to write them out
 * (SYNCHRONIZE CACHE) when no write came for a second, before it is ejected,
 * and before the computer goes off (powerd: USB_SYNC).
 *
 * The units (rat/usb.h) are served on "usb"; usbstor gives each a block
 * device name. One buffer serves every transfer: xhcid does one thing at
 * a time.
 */

#include "rat.h"
#include "stor.h"

#define CBW_SIG 0x43425355u     /* "USBC" */
#define CSW_SIG 0x53425355u     /* "USBS" */
#define IO_SIZE (16 * 1024)     /* 4 KiB asked for, and two device sectors around it */
#define SYNC_AFTER_MS 1000      /* the cache is written out this long after the last write */
#define DISC_POLL_MS 2000       /* how often a CD/DVD drive is asked what is in it */

struct unit {
    struct usb_unit pub;        /* what USB_LIST shows */
    int dev;                    /* the device in xhcid's table */
    uint32_t tag;
    int64_t hands_off;          /* BLOCK_SCSI's time (ns): no polling until 15 s after */
    int64_t written;            /* the last write's time (ns), until the cache is written out */
    int no_sync;                /* it does not know SYNCHRONIZE CACHE */
    int sync_failed;            /* how often that failed otherwise, in a row */
    int bogus_residue;          /* its CSWs name a residue where there is none */
};

#define HANDS_OFF_NS (15LL * 1000000000LL)

static int hands_off(const struct unit *u)
{
    return u->hands_off && sys_clock() - u->hands_off < HANDS_OFF_NS;
}

static struct unit units[USB_UNITS];
static uint32_t gen = 1, next_id = 1;
static uint8_t *io_v, *cmd_v;   /* the data buffer; a page: CBW (0), CSW (64), sense (128) */
static uint64_t io_p, cmd_p;
static int64_t watcher = -1;    /* a USB_WATCH caller waiting, and the generation it has */
static uint32_t watcher_gen;

static void put32le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static uint32_t get32le(const uint8_t *b)
{
    return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* SCSI numbers are big-endian. */
static void put_be(uint8_t *b, uint64_t v, int bytes)
{
    for (int i = bytes - 1; i >= 0; i--, v >>= 8)
        b[i] = (uint8_t)v;
}

static uint64_t get_be(const uint8_t *b, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++)
        v = v << 8 | b[i];
    return v;
}

static int buffers(void)
{
    if (io_v)
        return 0;
    struct rat_dma a, b;
    if (sys_dma_alloc(IO_SIZE, &a) < 0 || sys_dma_alloc(4096, &b) < 0)
        return -1;
    io_v = (uint8_t *)a.vaddr;
    io_p = a.paddr;
    cmd_v = (uint8_t *)b.vaddr;
    cmd_p = b.paddr;
    return 0;
}

/* How long a command may take: those that only ask are answered at once or
   not at all (meanwhile no other USB disk is served), a disk may have to
   start turning first, and burning has steps that take long. */
static uint32_t patience(const struct unit *u, uint8_t command)
{
    switch (command) {
    case 0x00: case 0x03: case 0x12: case 0x25: case 0x9E:
        return 5000;            /* ready?, sense, INQUIRY, capacity */
    }
    return u->pub.type == USB_TYPE_CDROM ? 60000 : 30000;
}

/* One command through BOT, its data (len bytes) at phys. 0 passed, 1
   failed (REQUEST SENSE says why), -1 the transport broke (the device has
   been reset; the command did not happen). *got: the data bytes that
   really went (a device may stop short and still say "passed"). */
static int bot(struct unit *u, const uint8_t *cb, int cblen, int in, uint32_t len, uint64_t phys,
               uint32_t *got)
{
    uint32_t ms = patience(u, cb[0]);
    *got = 0;
    uint8_t *w = cmd_v, *s = cmd_v + 64;
    memset(w, 0, 31);
    put32le(w, CBW_SIG);
    put32le(w + 4, ++u->tag);
    put32le(w + 8, len);
    w[12] = in ? 0x80 : 0;
    w[13] = u->pub.lun;
    int sub = xhc_subclass(u->dev);
    w[14] = (uint8_t)((sub == 2 || sub == 5) && cblen < 12 ? 12 : cblen);
    memcpy(w + 15, cb, (size_t)cblen);
    uint32_t moved;
    if (xhc_bulk(u->dev, 0, cmd_p, 31, &moved, 5000) < 0) {
        xhc_bot_reset(u->dev);
        return -1;
    }
    if (len) {
        int r = xhc_bulk(u->dev, in, phys, len, &moved, ms);
        if (r < -1) {
            xhc_bot_reset(u->dev);
            return -1;
        }
        /* r == -1: the device stalled the data (it had less, or an
           error): the endpoint is clear again, the status follows. */
        *got = moved;
    }
    int r = xhc_bulk(u->dev, 1, cmd_p + 64, 13, &moved, ms);
    if (r == -1)                        /* a stall before the status: once more */
        r = xhc_bulk(u->dev, 1, cmd_p + 64, 13, &moved, ms);
    if (r < 0 || moved < 13 || get32le(s) != CSW_SIG || get32le(s + 4) != u->tag || s[12] > 1) {
        xhc_bot_reset(u->dev);
        return -1;
    }
    /* The residue: what it did not take or give. Some devices fill in
       nonsense: one that does so for INQUIRY or READ CAPACITY, whose whole
       answer came, is not believed (Linux does the same). */
    uint32_t residue = get32le(s + 8);
    if (s[12] == 0 && residue && *got == len &&
        ((cb[0] == 0x12 && len == 36) || (cb[0] == 0x25 && len == 8)))
        u->bogus_residue = 1;
    if (residue && !u->bogus_residue) {
        uint32_t took = residue < len ? len - residue : 0;
        if (took < *got)
            *got = took;
    }
    return s[12];
}

/* A command; 0, or -1 with the sense key and ASC (0xFF: no answer). All of
   its data must have moved (INQUIRY's may be less): else -1 and 0xFF. */
static int scsi(struct unit *u, const uint8_t *cb, int cblen, int in, uint32_t len,
                uint8_t *key, uint8_t *asc)
{
    *key = 0xFF;
    *asc = 0;
    uint32_t got;
    int r = bot(u, cb, cblen, in, len, io_p, &got);
    if (r == 0 && got < len && cb[0] != 0x12) {
        rat_printf("xhcid: %s: command %x moved %u of %u bytes\n", xhc_where(u->dev), cb[0], got,
                   len);
        return -1;
    }
    if (r == 0)
        return 0;
    if (r == 1) {
        /* REQUEST SENSE, into the command page: the data buffer may hold
           a write to try again. */
        uint8_t rs[6] = { 0x03, 0, 0, 0, 18, 0 };
        memset(cmd_v + 128, 0, 18);
        if (bot(u, rs, 6, 1, 18, cmd_p + 128, &got) == 0 && got >= 3) {
            *key = cmd_v[128 + 2] & 0x0F;
            *asc = cmd_v[128 + 12];
        }
    }
    return -1;
}

/* TEST UNIT READY until it is (a fresh device or medium reports unit
   attention first, a disk spins up): 1 ready, 0 not (no medium). */
static int ready(struct unit *u)
{
    for (int t = 0; t < 30; t++) {
        uint8_t cb[6] = { 0 }, key, asc;
        if (scsi(u, cb, 6, 0, 0, &key, &asc) == 0)
            return 1;
        if ((key == 2 && asc == 0x3A) || key == 0xFF)
            return 0;
        sys_sleep(100);
    }
    return 0;
}

/* READ CAPACITY: the size and the sector size; blocks 0 if it cannot. */
static void capacity(struct unit *u)
{
    uint8_t key, asc;
    uint8_t c10[10] = { 0x25 };
    u->pub.blocks = 0;
    if (scsi(u, c10, 10, 1, 8, &key, &asc) < 0)
        return;
    uint64_t last = get_be(io_v, 4);
    uint32_t size = (uint32_t)get_be(io_v + 4, 4);
    if (last == 0xFFFFFFFFu) {                          /* 2 TiB or more */
        uint8_t c16[16] = { 0x9E, 0x10 };
        put_be(c16 + 10, 32, 4);
        if (scsi(u, c16, 16, 1, 32, &key, &asc) < 0)
            return;
        last = get_be(io_v, 8);
        size = (uint32_t)get_be(io_v + 8, 4);
    }
    if (size != 512 && size != 1024 && size != 2048 && size != 4096) {
        rat_printf("xhcid: %s: %u-byte sectors: not served\n", xhc_where(u->dev), size);
        return;
    }
    u->pub.sector = size;
    u->pub.blocks = (last + 1) * (size / BLOCK_SIZE);
}

/* The medium of CD/DVD unit u changed (or may have): read what is in it
   now, and count the change. A disc that came makes an ejected drive
   usable again. */
static void medium_changed(struct unit *u, int present)
{
    uint64_t before = u->pub.blocks;
    u->pub.blocks = 0;
    if (present)
        capacity(u);
    if (!before && !u->pub.blocks)
        return;                         /* still empty: nothing changed */
    if (u->pub.blocks)
        u->pub.ejected = 0;
    u->pub.medium++;
    gen++;
    if (u->pub.blocks)
        rat_printf("xhcid: %s %s (%s): a disc, %lu MiB\n", u->pub.vendor, u->pub.product,
                   u->pub.where, u->pub.blocks / 2048);
    else
        rat_printf("xhcid: %s %s (%s): the disc was taken out\n", u->pub.vendor,
                   u->pub.product, u->pub.where);
}

static void trim(char *out, const uint8_t *in, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++)
        out[k++] = in[i] >= 32 && in[i] < 127 ? (char)in[i] : ' ';
    while (k > 0 && out[k - 1] == ' ')
        k--;
    out[k] = '\0';
}

void stor_attach(int dev)
{
    if (buffers() < 0) {
        print("xhcid: dma_alloc failed\n");
        return;
    }
    int luns = xhc_max_lun(dev) + 1;
    for (int lun = 0; lun < luns && lun < 4; lun++) {
        int i = 0;
        while (i < USB_UNITS && units[i].pub.present)
            i++;
        if (i == USB_UNITS) {
            rat_printf("xhcid: %s: more than %d storage units\n", xhc_where(dev), USB_UNITS);
            return;
        }
        struct unit *u = &units[i];
        memset(u, 0, sizeof *u);
        u->dev = dev;
        u->pub.lun = (uint8_t)lun;
        uint8_t cb[6] = { 0x12, 0, 0, 0, 36, 0 }, key, asc;   /* INQUIRY */
        memset(io_v, 0, 36);
        if (scsi(u, cb, 6, 1, 36, &key, &asc) < 0) {
            rat_printf("xhcid: %s: LUN %d does not answer INQUIRY\n", xhc_where(dev), lun);
            if (key == 0xFF)
                return;                 /* nothing at all: nor will the others */
            continue;
        }
        u->pub.type = io_v[0] & 0x1F;
        u->pub.removable = io_v[1] >> 7;
        trim(u->pub.vendor, io_v + 8, 8);
        trim(u->pub.product, io_v + 16, 16);
        if (u->pub.type != USB_TYPE_DISK && u->pub.type != USB_TYPE_CDROM &&
            u->pub.type != 0x0E) {                          /* 0x0E: "simplified" disk */
            rat_printf("xhcid: %s: LUN %d is a SCSI device of type %u: not served\n",
                       xhc_where(dev), lun, u->pub.type);
            continue;
        }
        if (ready(u))
            capacity(u);
        memcpy(u->pub.where, xhc_where(dev), sizeof u->pub.where - 1);
        u->pub.id = next_id++;
        u->pub.present = 1;
        gen++;
        if (u->pub.blocks)
            rat_printf("xhcid: %s: storage unit %d (LUN %d): '%s %s', %lu MiB, %u-byte sectors\n",
                       u->pub.where, i, lun, u->pub.vendor, u->pub.product,
                       u->pub.blocks / 2048, u->pub.sector);
        else
            rat_printf("xhcid: %s: storage unit %d (LUN %d): '%s %s', no medium\n",
                       u->pub.where, i, lun, u->pub.vendor, u->pub.product);
    }
}

void stor_detach(int dev)
{
    for (int i = 0; i < USB_UNITS; i++)
        if (units[i].pub.present && units[i].dev == dev) {
            memset(&units[i], 0, sizeof units[i]);
            gen++;
        }
}

/* A disk's or a reader's medium went, or is another one: a new unit, with a
   new id, so nothing meant for the old one reaches it. */
static void other_medium(struct unit *u, int present)
{
    u->pub.blocks = 0;
    if (present && ready(u))
        capacity(u);
    u->pub.id = next_id++;
    u->pub.medium++;
    u->written = 0;
    gen++;
    if (u->pub.blocks)
        rat_printf("xhcid: %s %s (%s): another medium, %lu MiB\n", u->pub.vendor, u->pub.product,
                   u->pub.where, u->pub.blocks / 2048);
    else
        rat_printf("xhcid: %s %s (%s): the medium was taken out\n", u->pub.vendor,
                   u->pub.product, u->pub.where);
}

/* After a command that failed: was it to say that a card reader's slot (or a
   removable disk) holds another medium, or none? It says so once, to
   whatever command comes first. Then the unit is a new one: 1. (Discs have
   medium_changed(); a fixed disk says 28h too, when it has been asleep.) */
static int swapped(struct unit *u, uint8_t key, uint8_t asc)
{
    if (!u->pub.removable || u->pub.type == USB_TYPE_CDROM ||
        !((key == 6 && asc == 0x28) || (key == 2 && asc == 0x3A)))
        return 0;
    other_medium(u, key == 6);
    return 1;
}

/* The device's cache to the medium. 0 (also when it knows no such command: it
   has no cache then, or tells nobody), RAT_EIO: what was written last may
   be lost, or RAT_ENOENT: the medium is another one. */
static int64_t sync_cache(struct unit *u)
{
    if (u->pub.type == USB_TYPE_CDROM || u->no_sync || !u->written)
        return 0;
    uint8_t key = 0, asc = 0;
    for (int t = 0; t < 2; t++) {
        uint8_t sync[10] = { 0x35 };                /* SYNCHRONIZE CACHE (10): all of it */
        int ok = scsi(u, sync, 10, 0, 0, &key, &asc) == 0;
        if (!ok && key == 5) {                      /* illegal request: unknown to it */
            u->no_sync = 1;
            ok = 1;
        }
        if (ok) {
            u->written = 0;
            u->sync_failed = 0;
            return 0;
        }
        if (swapped(u, key, asc))
            return RAT_ENOENT;
        if (key != 6)                               /* unit attention, a reset: once more */
            break;
    }
    u->sync_failed++;
    rat_printf("xhcid: %s %s: its cache is not written out (sense %x/%x)\n", u->pub.vendor,
               u->pub.product, key, asc);
    return RAT_EIO;
}

/* USB_EJECT: the device's cache to the medium, then stop (and, for a
   drive, open the tray). A stick that knows neither command is still
   safe to pull out: every write was answered after the device took it,
   and few sticks cache writes past the CSW. RAT_EIO if the cache could not
   be written: it is not ejected then. */
static int64_t eject(struct unit *u)
{
    uint8_t key, asc;
    int64_t r = sync_cache(u);
    if (r < 0)
        return r;
    uint8_t stop[6] = { 0x1B, 0, 0, 0, 0x02, 0 };   /* START STOP UNIT: LoEj, not Start */
    if (scsi(u, stop, 6, 0, 0, &key, &asc) < 0)
        rat_printf("xhcid: %s %s: no START STOP UNIT (sense %x/%x)\n", u->pub.vendor,
                   u->pub.product, key, asc);
    u->pub.ejected = 1;
    gen++;
    rat_printf("xhcid: %s %s (%s, LUN %u) ejected: it can be pulled out\n", u->pub.vendor,
               u->pub.product, u->pub.where, u->pub.lun);
    return 0;
}

/* Read or write n device sectors from lba through io_v. 0 or RAT_E*. */
static int64_t rw(struct unit *u, int write, uint64_t lba, uint32_t n)
{
    uint8_t cb[16] = { 0 }, key, asc;
    int len;
    if (lba + n > 0xFFFFFFFFu) {
        cb[0] = write ? 0x8A : 0x88;
        put_be(cb + 2, lba, 8);
        put_be(cb + 10, n, 4);
        len = 16;
    } else {
        cb[0] = write ? 0x2A : 0x28;
        put_be(cb + 2, lba, 4);
        put_be(cb + 7, n, 2);
        len = 10;
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        if (scsi(u, cb, len, !write, n * u->pub.sector, &key, &asc) == 0) {
            if (write)
                u->written = sys_clock();
            return 0;
        }
        if (key == 6 && asc == 0x28 && u->pub.type == USB_TYPE_CDROM) {
            medium_changed(u, 1);       /* another disc: not the one being read */
            return RAT_EIO;
        }
        if (swapped(u, key, asc))
            return RAT_ENOENT;
        if (key != 6)                   /* unit attention: once more */
            break;
    }
    if (key == 7)
        return RAT_EROFS;               /* data protect: the write-protect switch */
    return RAT_EIO;
}

static uint8_t reply[BLOCK_SCSI_REPLY_MAX];

/* BLOCK_SCSI on a drive: the caller's command as it is, its data through
   io_v; the sense, with its qualifier, in res. 0, or RAT_EIO if the
   transport broke (the device was reset). */
static int64_t scsi_raw(struct unit *u, const struct block_scsi *s, const uint8_t *out,
                        struct block_scsi_result *res)
{
    memset(res, 0, sizeof *res);
    uint32_t len = s->dir == BLOCK_SCSI_NONE ? 0 : s->len;
    if (s->dir == BLOCK_SCSI_OUT)
        memcpy(io_v, out, len);
    int cblen = s->cdb_len >= 6 && s->cdb_len <= 16 ? s->cdb_len : 12;
    uint32_t got;
    int r = bot(u, s->cdb, cblen, s->dir == BLOCK_SCSI_IN, len, io_p, &got);
    if (r < 0)
        return RAT_EIO;
    if (r == 0) {
        res->len = s->dir == BLOCK_SCSI_IN ? got : 0;
        return 0;
    }
    res->status = 2;
    res->key = 0xFF;
    uint8_t rs[6] = { 0x03, 0, 0, 0, 18, 0 };
    memset(cmd_v + 128, 0, 18);
    if (bot(u, rs, 6, 1, 18, cmd_p + 128, &got) == 0 && got >= 3) {
        res->key = cmd_v[128 + 2] & 0x0F;
        res->asc = cmd_v[128 + 12];
        res->ascq = cmd_v[128 + 13];
        swapped(u, res->key, res->asc);
    }
    return 0;
}

static void reply_list(uint64_t client)
{
    static struct usb_list_reply l;
    memset(&l, 0, sizeof l);
    l.gen = gen;
    l.count = USB_UNITS;
    for (int i = 0; i < USB_UNITS; i++)
        l.units[i] = units[i].pub;
    sys_reply(client, &l, sizeof l);
}

/* A block request for unit u: the reply's length. */
static uint64_t block_io(struct unit *u, const struct block_request *rq, const uint8_t *data,
                         uint64_t data_len)
{
    struct block_reply *rp = (struct block_reply *)reply;
    rp->status = 0;
    if (rq->op == BLOCK_SCSI) {
        const struct block_scsi *s = (const struct block_scsi *)data;
        struct block_scsi_result *res = (struct block_scsi_result *)(rp + 1);
        rp->block_count = u->pub.blocks;
        if (u->pub.type != USB_TYPE_CDROM || data_len < sizeof *s || s->dir > BLOCK_SCSI_OUT ||
            (s->dir != BLOCK_SCSI_NONE && (!s->len || s->len > BLOCK_SCSI_DATA_MAX)) ||
            (s->dir == BLOCK_SCSI_OUT && data_len < sizeof *s + s->len)) {
            rp->status = RAT_EINVAL;
            return sizeof *rp;
        }
        u->hands_off = sys_clock();
        rp->status = scsi_raw(u, s, (const uint8_t *)(s + 1), res);
        if (rp->status < 0)
            return sizeof *rp;
        memcpy(res + 1, io_v, res->len);
        return sizeof *rp + sizeof *res + res->len;
    }
    if (rq->op == BLOCK_INFO) {
        if (!u->pub.blocks && u->pub.removable && !hands_off(u) && ready(u)) {  /* a card or disc came */
            capacity(u);
            if (u->pub.blocks) {
                u->pub.medium++;
                gen++;
            }
        }
        rp->block_count = u->pub.blocks;
        return sizeof *rp;
    }
    rp->block_count = u->pub.blocks;
    if (rq->op != BLOCK_READ && rq->op != BLOCK_WRITE) {
        rp->status = RAT_EINVAL;        /* claims are usbstor's */
        return sizeof *rp;
    }
    if (!u->pub.blocks) {
        rp->status = RAT_EIO;           /* no medium */
        return sizeof *rp;
    }
    if (rq->count < 1 || rq->count > BLOCK_MAX_PER_REQUEST || rq->first >= u->pub.blocks ||
        rq->count > u->pub.blocks - rq->first ||
        (rq->op == BLOCK_WRITE && data_len < (uint64_t)rq->count * BLOCK_SIZE)) {
        rp->status = RAT_EINVAL;
        return sizeof *rp;
    }
    if (rq->op == BLOCK_WRITE && u->pub.type == USB_TYPE_CDROM) {
        rp->status = RAT_EROFS;
        return sizeof *rp;
    }
    uint32_t per = u->pub.sector / BLOCK_SIZE;
    uint64_t s0 = rq->first / per;
    uint64_t s1 = (rq->first + rq->count + per - 1) / per;
    uint32_t ns = (uint32_t)(s1 - s0), off = (uint32_t)(rq->first % per) * BLOCK_SIZE;
    uint32_t bytes = rq->count * BLOCK_SIZE;
    int64_t r;
    if (rq->op == BLOCK_READ) {
        r = rw(u, 0, s0, ns);
        if (r == 0) {
            memcpy(reply + sizeof *rp, io_v + off, bytes);
            return sizeof *rp + bytes;
        }
    } else {
        r = 0;
        if (off || bytes % u->pub.sector)               /* part of a sector: read it first */
            r = rw(u, 0, s0, ns);
        if (r == 0) {
            memcpy(io_v + off, data, bytes);
            r = rw(u, 1, s0, ns);
        }
    }
    rp->status = r;
    return sizeof *rp;
}

void stor_call(uint64_t client, uint32_t uid, const uint8_t *call, uint64_t len)
{
    const struct usb_request *rq = (const struct usb_request *)call;
    struct block_reply *rp = (struct block_reply *)reply;
    memset(rp, 0, sizeof *rp);
    if (len < sizeof *rq || len > STOR_CALL_MAX) {
        rp->status = RAT_EINVAL;
    } else if (rq->op == USB_LIST) {
        reply_list(client);
        return;
    } else if (uid != 0) {
        rp->status = RAT_EPERM;
    } else if (rq->op == USB_WATCH) {
        if (rq->gen != gen) {
            reply_list(client);
            return;
        }
        if (watcher >= 0)               /* one waiter: the one before goes now */
            reply_list((uint64_t)watcher);
        watcher = (int64_t)client;
        watcher_gen = rq->gen;
        return;
    } else if (rq->op == USB_IO) {
        const struct block_request *b = (const struct block_request *)(call + sizeof *rq);
        if (rq->unit >= USB_UNITS || !units[rq->unit].pub.present ||
            units[rq->unit].pub.id != rq->id || units[rq->unit].pub.ejected) {
            rp->status = RAT_ENOENT;    /* unplugged, or ejected */
        } else if (len < sizeof *rq + sizeof *b) {
            rp->status = RAT_EINVAL;
        } else {
            uint64_t head = sizeof *rq + sizeof *b;
            uint64_t n = block_io(&units[rq->unit], b, call + head, len - head);
            sys_reply(client, reply, n);
            return;
        }
    } else if (rq->op == USB_EJECT) {
        if (rq->unit >= USB_UNITS || !units[rq->unit].pub.present ||
            units[rq->unit].pub.id != rq->id || units[rq->unit].pub.ejected) {
            rp->status = RAT_ENOENT;
        } else {
            rp->status = eject(&units[rq->unit]);
        }
    } else if (rq->op == USB_SYNC) {
        for (int i = 0; i < USB_UNITS; i++)
            if (units[i].pub.present && !units[i].pub.ejected &&
                sync_cache(&units[i]) == RAT_EIO)
                rp->status = RAT_EIO;
    } else {
        rp->status = RAT_EINVAL;
    }
    sys_reply(client, rp, sizeof *rp);
}

/* Ask every CD/DVD drive what is in it (TEST UNIT READY, one try). */
static void poll_discs(void)
{
    for (int i = 0; i < USB_UNITS; i++) {
        struct unit *u = &units[i];
        if (!u->pub.present || u->pub.type != USB_TYPE_CDROM || hands_off(u))
            continue;                   /* (burn is at it: as it was) */
        uint8_t cb[6] = { 0 }, key, asc;
        if (scsi(u, cb, 6, 0, 0, &key, &asc) == 0) {
            if (!u->pub.blocks)
                medium_changed(u, 1);   /* ready, and we had none: one came */
        } else if (key == 6 && asc == 0x28) {
            medium_changed(u, 1);       /* "medium may have changed" */
        } else if (key == 2 && asc == 0x3A) {
            if (u->pub.blocks)
                medium_changed(u, 0);   /* no medium: taken out */
        }                               /* else: becoming ready, or no answer: next time */
    }
}

void stor_tick(void)
{
    static int64_t next_poll;
    int64_t now = sys_clock();
    if (now >= next_poll) {
        poll_discs();
        next_poll = now + (int64_t)DISC_POLL_MS * 1000000;
    }
    for (int i = 0; i < USB_UNITS; i++) {
        struct unit *u = &units[i];
        if (u->pub.present && !u->pub.ejected && u->written && u->sync_failed < 2 &&
            now - u->written > (int64_t)SYNC_AFTER_MS * 1000000 && sync_cache(u) == RAT_EIO)
            u->written = now;           /* (once more later; then only when ejected) */
    }
    if (watcher >= 0 && watcher_gen != gen) {
        reply_list((uint64_t)watcher);
        watcher = -1;
    }
}
