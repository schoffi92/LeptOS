/*
 * burn - write an ISO image to a CD or DVD (root).
 *
 *   burn info  cdN                     the drive, the disc, how much room
 *   burn blank [-full] cdN             erase a CD-RW or DVD-RW (quick: only
 *                                      the table of contents, unless -full)
 *   burn write [-speed N] [-dummy] [-verify] [-noeject] cdN IMAGE.iso
 *
 * It talks to the drive in its own language, the SCSI MultiMedia Commands
 * (MMC), sent one by one through the drive's block device (BLOCK_SCSI:
 * cd0-cd3 SATA through satacd and ahcid, cd4-cd7 USB through usbstor and
 * xhcid). What it says, for each kind of disc:
 *
 *   CD-R, CD-RW        Track At Once: MODE SELECT's write parameters page
 *                      (one data track, Mode 1, no next session), the image
 *                      in WRITE(10)s from the track's next writable address,
 *                      SYNCHRONIZE CACHE, CLOSE TRACK, CLOSE SESSION (the
 *                      disc is closed: it reads anywhere).
 *   DVD-R, DVD-RW      the same with incremental writing.
 *   (sequential)
 *   DVD+R              no write parameters: write, close the track,
 *                      finalize the disc.
 *   DVD+RW, DVD-RAM,   overwritable: written from sector 0 (a new DVD+RW
 *   DVD-RW (restricted formatted first), then SYNCHRONIZE CACHE.
 *   overwrite)
 *
 * A disc must be blank (or overwritable); a CD-RW or DVD-RW with something
 * on it is blanked first: burn blank. A disc that is mounted is refused
 * (disks unmount first): isofs would read under the writing.
 *
 * -dummy writes with the laser off (CD-R/RW, DVD-R/RW: the drive goes
 * through it all, the disc stays blank); -verify reads the disc back and
 * compares it with the image; -speed N asks for N x (the drive picks the
 * nearest it can); -noeject leaves the tray shut (the disc is then
 * mounted by itself once the drive settles).
 *
 * Exit codes: 0 done; 1 usage or a failure; 2 no such drive, or no disc;
 * 3 the disc cannot be written (pressed, full, or not blank); 4 the drive
 * is busy (mounted); 5 the image does not fit; 6 the drive refused a write
 * or the verify found a difference.
 *
 * Every command goes through the burn: none of it has run on emulators
 * (VirtualBox and QEMU have no writing drives), only info and the
 * refusals.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fs.h>

#include "rat.h"
#include <rat/block.h>
#include <rat/mount.h>

static int64_t dev = -1;
static const char *disk;
static int quiet;

static uint8_t call_buf[BLOCK_SCSI_CALL_MAX];
static uint8_t reply_buf[BLOCK_SCSI_REPLY_MAX];

static struct block_scsi_result last;   /* the last command's answer */

static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 8); b[1] = (uint8_t)v; }
static void put32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}
static uint32_t get16(const uint8_t *b) { return (uint32_t)b[0] << 8 | b[1]; }
static uint32_t get32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* One command. 0 good; 1 check condition (the sense in `last`); a
   negative RAT_E* if it did not reach the drive. IN data lands in `data`. */
static int cmd(const uint8_t *cdb, int dir, void *data, uint32_t len)
{
    struct block_request *rq = (struct block_request *)call_buf;
    struct block_scsi *s = (struct block_scsi *)(rq + 1);
    memset(rq, 0, sizeof *rq + sizeof *s);
    rq->op = BLOCK_SCSI;
    memcpy(s->cdb, cdb, 12);
    s->cdb_len = 12;
    s->dir = (uint8_t)dir;
    s->len = dir == BLOCK_SCSI_NONE ? 0 : len;
    uint64_t size = sizeof *rq + sizeof *s;
    if (dir == BLOCK_SCSI_OUT) {
        memcpy(s + 1, data, len);
        size += len;
    }
    memset(&last, 0, sizeof last);
    int64_t n = sys_call((uint64_t)dev, call_buf, size, reply_buf, sizeof reply_buf);
    const struct block_reply *rp = (const struct block_reply *)reply_buf;
    if (n < (int64_t)sizeof *rp)
        return n < 0 ? (int)n : RAT_EIO;
    if (rp->status < 0)
        return (int)rp->status;
    if ((uint64_t)n < sizeof *rp + sizeof last)
        return RAT_EIO;
    memcpy(&last, rp + 1, sizeof last);
    if (last.status)
        return 1;
    if (dir == BLOCK_SCSI_IN) {
        uint32_t got = last.len < len ? last.len : len;
        memcpy(data, reply_buf + sizeof *rp + sizeof last, got);
        if (got < len)
            memset((uint8_t *)data + got, 0, len - got);
    }
    return 0;
}

static void say_sense(const char *what)
{
    fprintf(stderr, "burn: %s: the drive says %X/%02X/%02X", what, last.key, last.asc, last.ascq);
    if (last.key == 2 && last.asc == 0x3A)
        fprintf(stderr, " (no disc)");
    else if (last.key == 5 && last.asc == 0x20)
        fprintf(stderr, " (it does not know the command)");
    else if (last.key == 5 && last.asc == 0x30)
        fprintf(stderr, " (the disc is the wrong kind for it)");
    else if (last.key == 5 && last.asc == 0x21)
        fprintf(stderr, " (past the end of the disc)");
    else if (last.key == 3)
        fprintf(stderr, " (a medium error: the disc)");
    else if (last.key == 4)
        fprintf(stderr, " (a hardware error: the drive)");
    else if (last.key == 5 && last.asc == 0x64)
        fprintf(stderr, " (the write parameters do not suit the disc)");
    fputc('\n', stderr);
}

/* Is the drive busy with a long operation (blanking, closing, writing out
   its buffer)? */
static int in_progress(void)
{
    return last.key == 2 && last.asc == 0x04 &&
           (last.ascq == 0x04 || last.ascq == 0x07 || last.ascq == 0x08 || last.ascq == 0x01);
}

/* TEST UNIT READY until the drive is done with a long operation, up to
   `minutes`; 0 ready, -1 not. */
static int wait_ready(int minutes, const char *what)
{
    uint8_t tur[12] = { 0x00 };
    long tries = (long)minutes * 60 * 4;
    for (long i = 0; i < tries; i++) {
        int r = cmd(tur, BLOCK_SCSI_NONE, NULL, 0);
        if (r == 0)
            return 0;
        if (r < 0)
            return -1;
        if (last.key == 6) {            /* unit attention (the disc's new state): again */
            usleep(250000);
            continue;
        }
        if (!in_progress()) {
            say_sense(what);
            return -1;
        }
        if (!quiet && i && i % 40 == 0)
            printf("burn: %s, still at it (%ld s)\n", what, i / 4);
        usleep(250000);
    }
    fprintf(stderr, "burn: %s: no end in %d minutes\n", what, minutes);
    return -1;
}

/* ---- what the drive and the disc are ---- */

struct disc {
    uint32_t profile;               /* GET CONFIGURATION's current profile */
    int have_info;
    int status;                     /* 0 blank, 1 appendable, 2 complete, 3 other */
    int erasable;
    uint32_t track;                 /* the next track's number */
    int nwa_valid;
    uint32_t nwa, free_blocks;      /* the next writable address, and room from it */
    uint32_t used_blocks;           /* READ CAPACITY: what is on it */
};

static const char *profile_name(uint32_t p)
{
    switch (p) {
    case 0x00: return "no disc";
    case 0x08: return "CD-ROM";
    case 0x09: return "CD-R";
    case 0x0A: return "CD-RW";
    case 0x10: return "DVD-ROM";
    case 0x11: return "DVD-R";
    case 0x12: return "DVD-RAM";
    case 0x13: return "DVD-RW (restricted overwrite)";
    case 0x14: return "DVD-RW (sequential)";
    case 0x15: return "DVD-R DL";
    case 0x16: return "DVD-R DL (jump)";
    case 0x1A: return "DVD+RW";
    case 0x1B: return "DVD+R";
    case 0x2B: return "DVD+R DL";
    case 0x40: return "BD-ROM";
    case 0x41: return "BD-R";
    case 0x42: return "BD-R (random)";
    case 0x43: return "BD-RE";
    default:   return "a disc of a kind burn does not know";
    }
}

static int is_cd(uint32_t p) { return p == 0x09 || p == 0x0A; }
static int is_seq_dvd(uint32_t p) { return p == 0x11 || p == 0x14 || p == 0x15; }
static int is_plus_r(uint32_t p) { return p == 0x1B || p == 0x2B; }
static int is_overwritable(uint32_t p) { return p == 0x12 || p == 0x13 || p == 0x1A; }

static void read_disc(struct disc *d)
{
    memset(d, 0, sizeof *d);
    uint8_t b[64];
    uint8_t gc[12] = { 0x46, 0x02, 0, 0, 0, 0, 0, 0, 8, 0 };    /* the header only */
    if (cmd(gc, BLOCK_SCSI_IN, b, 8) == 0)
        d->profile = get16(b + 6);
    uint8_t di[12] = { 0x51, 0, 0, 0, 0, 0, 0, 0, 34, 0 };
    if (cmd(di, BLOCK_SCSI_IN, b, 34) == 0) {
        d->have_info = 1;
        d->status = b[2] & 3;
        d->erasable = (b[2] >> 4) & 1;
        d->track = ((uint32_t)b[11] << 8 | b[6]) + 1;  /* after the last session's last track */
    }
    /* The track to write: the "invisible" one after the last (0xFF), or on
       an overwritable disc track 1. */
    uint8_t ti[12] = { 0x52, 0x01, 0, 0, 0, 0xFF, 0, 0, 36, 0 };
    if (is_overwritable(d->profile))
        ti[5] = 1;
    if (cmd(ti, BLOCK_SCSI_IN, b, 36) == 0) {
        d->track = (uint32_t)b[32] << 8 | b[2];
        d->nwa_valid = b[7] & 1;
        d->nwa = get32(b + 12);
        d->free_blocks = get32(b + 16);
        if (is_overwritable(d->profile))
            d->free_blocks = get32(b + 24);         /* the track's size */
    }
    uint8_t rc[12] = { 0x25 };
    if (cmd(rc, BLOCK_SCSI_IN, b, 8) == 0 && get32(b))
        d->used_blocks = get32(b) + 1;
}

static int open_drive(const char *name, int claim)
{
    disk = name;
    if (strncmp(name, "cd", 2) || !name[2] || name[3]) {
        fprintf(stderr, "burn: '%s' is not a CD/DVD drive (cd0 ... cd7: disks lists them)\n", name);
        return 2;
    }
    dev = sys_lookup(name);
    if (dev < 0) {
        fprintf(stderr, "burn: no drive %s (disks lists them)\n", name);
        return 2;
    }
    if (!claim)
        return 0;
    struct block_request rq = { .op = BLOCK_CLAIM };
    struct block_reply rp;
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp);
    if (n >= (int64_t)sizeof rp && rp.status == RAT_EPERM) {
        fprintf(stderr, "burn: only root writes discs: sudo burn ...\n");
        return 1;
    }
    if (n >= (int64_t)sizeof rp && rp.status == RAT_EBUSY) {
        static struct mount_entry t[MOUNT_MAX];
        char server[24];
        snprintf(server, sizeof server, "iso-%s", name);
        int64_t m = fs_mount_list(t, MOUNT_MAX);
        for (int i = 0; i < m && i < MOUNT_MAX; i++)
            if (!strcmp(t[i].server, server)) {
                fprintf(stderr, "burn: the disc in %s is mounted at %s: sudo disks unmount %s first\n",
                        name, t[i].at, t[i].at);
                return 4;
            }
        fprintf(stderr, "burn: %s is in use by another program\n", name);
        return 4;
    }
    return 0;
}

static int need_root(int r)
{
    if (r == RAT_EPERM)
        fprintf(stderr, "burn: only root talks to a drive: sudo burn ...\n");
    else if (r == RAT_EBUSY)
        fprintf(stderr, "burn: %s is mounted: sudo disks unmount it first\n", disk);
    else if (r == RAT_EINVAL)
        fprintf(stderr, "burn: %s does not take drive commands\n", disk);
    else
        fprintf(stderr, "burn: %s does not answer (%d)\n", disk, r);
    return r == RAT_EBUSY ? 4 : r == RAT_EINVAL ? 2 : 1;
}

/* ---- burn info ---- */

static int info(const char *name)
{
    int r = open_drive(name, 0);
    if (r)
        return r;
    uint8_t b[96];
    uint8_t inq[12] = { 0x12, 0, 0, 0, 36, 0 };
    r = cmd(inq, BLOCK_SCSI_IN, b, 36);
    if (r < 0)
        return need_root(r);
    char vendor[9], product[17];
    memcpy(vendor, b + 8, 8);
    memcpy(product, b + 16, 16);
    vendor[8] = product[16] = '\0';
    for (int i = 7; i >= 0 && vendor[i] == ' '; i--)
        vendor[i] = '\0';
    for (int i = 15; i >= 0 && product[i] == ' '; i--)
        product[i] = '\0';
    printf("%s: %s %s\n", name, vendor, product);

    /* What it writes: the profiles it lists (GET CONFIGURATION, feature 0). */
    uint8_t gc[12] = { 0x46, 0x02, 0, 0, 0, 0, 0, 0, 96, 0 };
    if (cmd(gc, BLOCK_SCSI_IN, b, 96) == 0 && get16(b + 8) == 0) {
        uint32_t n = b[11] / 4;
        int writes = 0;
        printf("  reads and writes:");
        for (uint32_t i = 0; i < n && 12 + i * 4 + 4 <= 96; i++) {
            uint32_t p = get16(b + 12 + i * 4);
            printf("%s %s", i ? "," : "", profile_name(p));
            writes |= p != 0x08 && p != 0x10 && p != 0x40 && p != 0x02 && p != 0x03 && p != 0x04 &&
                      p != 0x05;
        }
        printf("\n");
        if (!writes)
            printf("  it reads only: no disc can be written in it\n");
    }
    struct disc d;
    read_disc(&d);
    if (!d.profile) {
        printf("  no disc in\n");
        return 0;
    }
    printf("  the disc: %s", profile_name(d.profile));
    if (d.have_info) {
        static const char *const st[] = { "blank", "appendable", "complete (closed)", "" };
        printf(", %s%s", st[d.status], d.erasable ? ", erasable" : "");
    }
    printf("\n");
    if (d.used_blocks)
        printf("  on it: %u sectors (%u MiB)\n", d.used_blocks, d.used_blocks / 512);
    if (d.status != 2 && d.free_blocks && d.profile != 0x08 && d.profile != 0x10)
        printf("  room for: %u sectors (%u MiB)\n", d.free_blocks, d.free_blocks / 512);
    return 0;
}

/* ---- burn blank ---- */

static int blank(const char *name, int full)
{
    int r = open_drive(name, 1);
    if (r)
        return r;
    struct disc d;
    read_disc(&d);
    if (!d.profile) {
        fprintf(stderr, "burn: no disc in %s\n", name);
        return 2;
    }
    if (d.profile != 0x0A && d.profile != 0x13 && d.profile != 0x14) {
        fprintf(stderr, "burn: the disc is a %s: only a CD-RW or a DVD-RW is blanked%s\n",
                profile_name(d.profile),
                is_overwritable(d.profile) ? " (this one is simply written over)" : "");
        return 3;
    }
    printf("burn: blanking the %s in %s%s...\n", profile_name(d.profile), name,
           full ? " (all of it: many minutes)" : "");
    /* BLANK, Immed: the drive answers at once and works on; TEST UNIT READY
       says when it is done. */
    uint8_t bl[12] = { 0xA1, (uint8_t)(0x10 | (full ? 0 : 1)) };
    r = cmd(bl, BLOCK_SCSI_NONE, NULL, 0);
    if (r < 0)
        return need_root(r);
    if (r) {
        say_sense("BLANK");
        return 6;
    }
    if (wait_ready(full ? 90 : 15, "blanking") < 0)
        return 6;
    printf("burn: %s is blank\n", name);
    return 0;
}

/* ---- burn write ---- */

/* The write parameters page (MODE SENSE, changed, MODE SELECT). */
static int write_parameters(uint32_t profile, int dummy)
{
    uint8_t b[72];
    uint8_t ms[12] = { 0x5A, 0, 0x05, 0, 0, 0, 0, 0, 72, 0 };
    if (cmd(ms, BLOCK_SCSI_IN, b, 72)) {
        say_sense("MODE SENSE (write parameters)");
        return -1;
    }
    uint32_t bd = get16(b + 6);             /* block descriptors: skipped */
    uint8_t *pg = b + 8 + bd;
    if (8 + bd + 2 > 72 || (pg[0] & 0x3F) != 0x05) {
        fprintf(stderr, "burn: the drive has no write parameters page\n");
        return -1;
    }
    uint32_t plen = pg[1] + 2u;
    if (8 + bd + plen > 72)
        plen = 72 - 8 - bd;
    uint8_t out[72];
    memset(out, 0, 8);                      /* the header: zeros on MODE SELECT */
    memcpy(out + 8, pg, plen);
    uint8_t *p = out + 8;
    p[0] &= 0x3F;                           /* PS is not sent back */
    p[2] = (uint8_t)(0x40 | (dummy ? 0x10 : 0) | (is_cd(profile) ? 0x01 : 0x00));
    /* BUFE (no buffer underruns), test write, write type: TAO (CD) or
       incremental (DVD-R) */
    p[3] = 0x04 | (is_cd(profile) ? 0 : 0x01);  /* no next session; data track
                                                   (CD: 4, DVD: 5) */
    p[4] = 0x08;                            /* Mode 1: 2048 bytes */
    p[5] = 0;                               /* link size */
    p[7] = 0;
    p[8] = 0x00;                            /* session format: CD-ROM */
    uint8_t sel[12] = { 0x55, 0x10, 0, 0, 0, 0, 0, 0, 0, 0 };
    put16(sel + 7, 8 + plen);
    if (cmd(sel, BLOCK_SCSI_OUT, out, 8 + plen)) {
        say_sense("MODE SELECT (write parameters)");
        return -1;
    }
    return 0;
}

static int close_disc(uint32_t profile, uint32_t track)
{
    uint8_t sync[12] = { 0x35, 0x02 };     /* SYNCHRONIZE CACHE, Immed */
    if (cmd(sync, BLOCK_SCSI_NONE, NULL, 0) && !in_progress()) {
        say_sense("SYNCHRONIZE CACHE");
        return -1;
    }
    if (wait_ready(20, "writing out the drive's buffer") < 0)
        return -1;
    if (is_overwritable(profile))
        return 0;
    uint8_t ct[12] = { 0x5B, 0x01, 0x01 };  /* CLOSE TRACK, Immed */
    put16(ct + 4, track);
    if (cmd(ct, BLOCK_SCSI_NONE, NULL, 0) && !in_progress()) {
        say_sense("CLOSE TRACK");
        return -1;
    }
    if (wait_ready(20, "closing the track") < 0)
        return -1;
    /* Close the session: with no next session (the write parameters), the
       disc. A DVD+R is finalized (6); others close the session (2). */
    uint8_t cs[12] = { 0x5B, 0x01, (uint8_t)(is_plus_r(profile) ? 0x06 : 0x02) };
    if (cmd(cs, BLOCK_SCSI_NONE, NULL, 0) && !in_progress()) {
        if (is_plus_r(profile) && last.key == 5) {
            cs[2] = 0x02;                   /* a drive without "finalize": close */
            if (cmd(cs, BLOCK_SCSI_NONE, NULL, 0) && !in_progress()) {
                say_sense("CLOSE SESSION");
                return -1;
            }
        } else {
            say_sense("CLOSE SESSION");
            return -1;
        }
    }
    return wait_ready(30, "closing the disc");
}

/* A new DVD+RW is formatted before its first write (in the background:
   writing can start at once). */
static int format_plus_rw(void)
{
    uint8_t list[12] = { 0, 0x02, 0, 8, 0xFF, 0xFF, 0xFF, 0xFF, 0x26 << 2, 0, 0, 0 };
    uint8_t fu[12] = { 0x04, 0x11 };        /* FORMAT UNIT: FmtData, list format 1 */
    if (cmd(fu, BLOCK_SCSI_OUT, list, sizeof list)) {
        say_sense("FORMAT UNIT");
        return -1;
    }
    return wait_ready(5, "formatting");
}

/* The image's `n` sectors from sector s on into b, zeros after its last
   byte. -1 if it cannot be read as far as it goes: a disc must not be
   written, or found good, with zeros for a part nobody could read. */
static int image_read(FILE *img, uint64_t bytes, uint32_t s, uint32_t n, uint8_t *b)
{
    uint64_t at = (uint64_t)s * 2048, want = at >= bytes ? 0 : bytes - at;
    if (want > (uint64_t)n * 2048)
        want = (uint64_t)n * 2048;
    memset(b, 0, (size_t)n * 2048);
    if (fread(b, 1, (size_t)want, img) == want)
        return 0;
    fprintf(stderr, "burn: cannot read the image at sector %u\n", s);
    return -1;
}

static int verify(FILE *img, uint64_t bytes, uint32_t lba0, uint32_t sectors)
{
    static uint8_t a[BLOCK_SCSI_DATA_MAX], b[BLOCK_SCSI_DATA_MAX];
    printf("burn: verifying...\n");
    wait_ready(2, "settling");
    fseek(img, 0, SEEK_SET);
    for (uint32_t s = 0; s < sectors; s += 4) {
        uint32_t n = sectors - s < 4 ? sectors - s : 4;
        uint8_t rd[12] = { 0x28 };
        put32(rd + 2, lba0 + s);
        put16(rd + 7, n);
        int r = cmd(rd, BLOCK_SCSI_IN, a, n * 2048);
        for (int t = 0; r == 1 && (last.key == 6 || in_progress()) && t < 20; t++) {
            usleep(250000);
            r = cmd(rd, BLOCK_SCSI_IN, a, n * 2048);
        }
        if (r) {
            if (r > 0)
                say_sense("READ (verify)");
            return -1;
        }
        if (image_read(img, bytes, s, n, b) < 0)
            return -1;
        if (memcmp(a, b, n * 2048)) {
            fprintf(stderr, "burn: the disc differs from the image at sector %u\n", s);
            return -1;
        }
    }
    printf("burn: the disc reads the same as the image\n");
    return 0;
}

static int write_image(const char *name, const char *image, int speed, int dummy, int check,
                       int eject)
{
    FILE *img = fopen(image, "rb");
    if (!img) {
        fprintf(stderr, "burn: cannot open %s\n", image);
        return 1;
    }
    fseek(img, 0, SEEK_END);
    long bytes = ftell(img);
    fseek(img, 0, SEEK_SET);
    if (bytes <= 0) {
        fprintf(stderr, "burn: %s is empty\n", image);
        fclose(img);
        return 1;
    }
    uint32_t sectors = (uint32_t)((bytes + 2047) / 2048);
    int r = open_drive(name, 1);
    if (r) {
        fclose(img);
        return r;
    }
    struct disc d;
    read_disc(&d);
    int rc = 0;
    if (!d.profile) {
        fprintf(stderr, "burn: no disc in %s\n", name);
        rc = 2;
    } else if (!is_cd(d.profile) && !is_seq_dvd(d.profile) && !is_plus_r(d.profile) &&
               !is_overwritable(d.profile)) {
        fprintf(stderr, "burn: the disc in %s is a %s: it cannot be written\n", name,
                profile_name(d.profile));
        rc = 3;
    } else if (!is_overwritable(d.profile) && d.have_info && d.status != 0) {
        fprintf(stderr, "burn: the %s in %s is not blank%s\n", profile_name(d.profile), name,
                d.erasable ? ": sudo burn blank first" : "");
        rc = 3;
    } else if (dummy && !is_cd(d.profile) && !is_seq_dvd(d.profile)) {
        fprintf(stderr, "burn: a %s has no test writing (-dummy)\n", profile_name(d.profile));
        rc = 3;
    }
    if (rc) {
        fclose(img);
        return rc;
    }
    if (d.profile == 0x1A && d.have_info && d.status == 0 && format_plus_rw() < 0) {
        fclose(img);
        return 6;
    }
    if (d.profile == 0x1A)
        read_disc(&d);
    uint32_t lba0 = is_overwritable(d.profile) ? 0 : d.nwa_valid ? d.nwa : 0;
    /* A CD track is at least 4 seconds (300 sectors): a smaller image is
       followed by zeros. */
    uint32_t total = is_cd(d.profile) && sectors < 300 ? 300 : sectors;
    if (d.free_blocks && total > d.free_blocks) {
        fprintf(stderr, "burn: %s needs %u sectors (%u MiB); the disc has room for %u (%u MiB)\n",
                image, sectors, sectors / 512, d.free_blocks, d.free_blocks / 512);
        fclose(img);
        return 5;
    }
    if (speed > 0) {
        uint8_t sp[12] = { 0xBB, 0, 0xFF, 0xFF };   /* SET CD SPEED: reading as fast as it can */
        put16(sp + 4, (uint32_t)speed * (is_cd(d.profile) ? 176 : 1385));
        if (cmd(sp, BLOCK_SCSI_NONE, NULL, 0))
            fprintf(stderr, "burn: the drive keeps its own speed\n");
    }
    if ((is_cd(d.profile) || is_seq_dvd(d.profile)) && write_parameters(d.profile, dummy) < 0) {
        fclose(img);
        return 6;
    }
    printf("burn: writing %s (%u MiB) to the %s in %s%s\n", image, sectors / 512,
           profile_name(d.profile), name, dummy ? ", laser off (-dummy)" : "");

    static uint8_t buf[BLOCK_SCSI_DATA_MAX];
    int shown = -1;
    for (uint32_t s = 0; s < total; s += 4) {
        uint32_t n = total - s < 4 ? total - s : 4;
        if (image_read(img, (uint64_t)bytes, s, n, buf) < 0) {
            fprintf(stderr, "burn: the write stopped at sector %u of %u\n", s, total);
            fclose(img);
            return 6;
        }
        uint8_t wr[12] = { 0x2A };
        put32(wr + 2, lba0 + s);
        put16(wr + 7, n);
        r = cmd(wr, BLOCK_SCSI_OUT, buf, n * 2048);
        /* "Long write in progress": the drive's buffer is full; it takes
           the same write again once there is room. */
        for (int t = 0; r == 1 && in_progress() && t < 4000; t++) {
            usleep(5000);
            r = cmd(wr, BLOCK_SCSI_OUT, buf, n * 2048);
        }
        if (r) {
            if (r > 0)
                say_sense("WRITE");
            else
                need_root(r);
            fprintf(stderr, "burn: the write stopped at sector %u of %u\n", s, total);
            fclose(img);
            return 6;
        }
        int pc = (int)((uint64_t)(s + n) * 100 / total);
        if (!quiet && pc / 5 != shown) {
            shown = pc / 5;
            printf("burn: %d%%\n", pc);
        }
    }
    if (!dummy && close_disc(d.profile, d.track ? d.track : 1) < 0) {
        fclose(img);
        return 6;
    }
    if (dummy)
        wait_ready(20, "finishing the test");
    rc = 0;
    if (check && !dummy && verify(img, (uint64_t)bytes, lba0, sectors) < 0)
        rc = 6;
    fclose(img);
    if (!rc)
        printf("burn: done%s\n", dummy ? " (a test: the disc is still blank)" : "");
    if (eject) {
        struct block_request ej = { .op = BLOCK_EJECT };
        struct block_reply ep;
        sys_call((uint64_t)dev, &ej, sizeof ej, &ep, sizeof ep);
    }
    return rc;
}

static void usage(void)
{
    fprintf(stderr, "usage: burn info cdN\n"
                    "       burn blank [-full] cdN\n"
                    "       burn write [-speed N] [-dummy] [-verify] [-noeject] [-q] cdN IMAGE.iso\n");
    exit(1);
}

int main(int argc, char **argv)
{
    static char errbuf[512];
    setvbuf(stderr, errbuf, _IOLBF, sizeof errbuf);     /* a message in one piece */
    if (argc < 3)
        usage();
    const char *what = argv[1];
    int full = 0, dummy = 0, check = 0, eject = 1, speed = 0;
    const char *args[2] = { NULL, NULL };
    int na = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-full"))
            full = 1;
        else if (!strcmp(argv[i], "-dummy"))
            dummy = 1;
        else if (!strcmp(argv[i], "-verify"))
            check = 1;
        else if (!strcmp(argv[i], "-noeject"))
            eject = 0;
        else if (!strcmp(argv[i], "-q"))
            quiet = 1;
        else if (!strcmp(argv[i], "-speed") && i + 1 < argc)
            speed = atoi(argv[++i]);
        else if (argv[i][0] == '-' || na == 2)
            usage();
        else
            args[na++] = argv[i];
    }
    if (!strcmp(what, "info") && na == 1)
        return info(args[0]);
    if (!strcmp(what, "blank") && na == 1)
        return blank(args[0], full);
    if (!strcmp(what, "write") && na == 2)
        return write_image(args[0], args[1], speed, dummy, check, eject);
    usage();
    return 1;
}
