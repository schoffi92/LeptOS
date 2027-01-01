/*
 * usbtest - a boot self-test for USB storage: xhcid's Bulk-Only and SCSI,
 * usbstor's block devices, diskpart on them, a filesystem mounted from one.
 *
 * With no USB storage (the usual VirtualBox VM: no xHCI) it is skipped.
 * The QEMU test machine (tools: qemu-usb) has two sticks: a 64 MiB one
 * with 512-byte sectors, an MBR and one ext2 partition labelled "usbtest"
 * holding hello.txt; and a 16 MiB one with 4096-byte sectors, blank.
 *
 * On every unit: its size as xhcid lists it; writing and reading back
 * sectors 64-79, between the MBR and the first partition (which starts at
 * 1 MiB), also three sectors from 77 -- not a whole 4 KiB sector, so a
 * 4096-byte device must read, change and write back -- then the old data
 * put back. On the stick with an MBR: the partition (usbNp1) is the
 * MBR's size; usbstor mounted it by itself (disks automount) at
 * /mnt/usbtest; hello.txt reads right; a new file of 20 KiB reads back the
 * same; disks eject unmounts it, ends its server and devices, and xhcid
 * lists the unit as ejected. On the blank 4K stick: mkfs.fat on the whole
 * disk, disks automount mounts it (a filesystem with no table), a file
 * written reads back, owned by root (no one at the screen), and it ejects.
 *
 * The QEMU machine also has a USB CD drive with the boot ISO in it: it is
 * cd4 (not usbN), the disc's size, read-only; usbstor mounted it at
 * /mnt/LEPTOS (its volume id), iso9660 from cd4; its kernel reads the same
 * as /proc/boot/kernel; burn's drive commands (INQUIRY, GET CONFIGURATION
 * under isofs's claim, others refused; burn info; burn write refused while
 * mounted, then, unmounted, as a pressed disc); disks eject opens the
 * tray. (tools: qrun then puts
 * the disc back and takes it out through QEMU's monitor, and looks for
 * usbstor serving and mounting it anew.)
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include <rat/usb.h>

static int failures, checks;
static uint8_t rq_buf[sizeof(struct usb_request) + sizeof(struct block_request) +
                      BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t rp_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

static void check(int ok, const char *what)
{
    rat_printf("usbtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok)
        failures++;
}

static int64_t lookup(const char *name, int ms)
{
    int64_t d = -1;
    for (int i = 0; i <= ms / 10 && d < 0; i++) {
        d = sys_lookup(name);
        if (d < 0)
            sys_sleep(10);
    }
    return d;
}

/* Start a program (args: argc strings, the first its name); its pid, or
   with `wait` its exit code. */
static int64_t run_ex(const char *path, const char *args, uint64_t size, uint64_t argc, int wait)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t len = (st.size + 4095) & ~4095ull;
    int64_t mem = sys_mmap(0, len);
    uint64_t got = 0;
    while (mem > 0 && got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, (uint8_t *)mem + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    if (mem < 0)
        return mem;
    int64_t pid = got == st.size ? sys_spawn_args((void *)mem, st.size, args, args, size, argc)
                                 : RAT_EIO;
    sys_munmap((uint64_t)mem, len);
    if (pid >= 0 && wait)
        return sys_wait((uint64_t)pid);
    if (pid >= 0)
        sys_detach((uint64_t)pid);
    return pid;
}

/* Run a program to its end, with these arguments: its exit code. */
static int64_t run_wait(const char *path, const char *const *av)
{
    static char args[128];
    size_t a = 0;
    uint64_t argc = 0;
    for (; av[argc]; argc++) {
        size_t len = strlen(av[argc]) + 1;
        if (a + len > sizeof args)
            return RAT_EINVAL;
        memcpy(args + a, av[argc], len);
        a += len;
    }
    return run_ex(path, args, a, argc, 1);
}

/* Wait (up to ms) until `path` exists (want 1) or not (want 0). */
static int wait_path(const char *path, int want, int ms)
{
    struct fs_stat st;
    for (int t = 0; t <= ms; t += 100) {
        if ((fs_stat(path, &st) >= 0) == want)
            return 1;
        sys_sleep(100);
    }
    return 0;
}

/* After disks eject `disk`: it, `server` and the mount are gone, and xhcid
   lists the unit (id) as ejected. */
static void ejected(int64_t usb, const char *disk, uint32_t id, const char *server,
                    const char *at_file)
{
    char what[80];
    const char *av[] = { "disks", "eject", disk, NULL };
    rat_snprintf(what, sizeof what, "disks eject %s", disk);
    check(run_wait("/bin/disks", av) == 0, what);
    check(wait_path(at_file, 0, 3000), "its volume is unmounted");
    int gone = 0;
    for (int t = 0; t < 30 && !gone; t++) {
        gone = sys_lookup(server) < 0 && sys_lookup(disk) < 0;
        if (!gone)
            sys_sleep(100);
    }
    check(gone, "its server and its block device are gone");
    static struct usb_list_reply l;
    struct usb_request rq = { .op = USB_LIST };
    int64_t n = sys_call((uint64_t)usb, &rq, sizeof rq, &l, sizeof l);
    int ej = 0;
    for (int i = 0; n >= (int64_t)sizeof l && i < USB_UNITS; i++)
        ej |= l.units[i].present && l.units[i].id == id && l.units[i].ejected;
    check(ej, "xhcid lists the unit as ejected");
    struct { struct usb_request h; struct block_request b; } io = {
        { .op = USB_IO }, { .op = BLOCK_INFO } };
    for (int i = 0; n >= (int64_t)sizeof l && i < USB_UNITS; i++)
        if (l.units[i].id == id) {
            io.h.unit = (uint32_t)i;
            io.h.id = id;
        }
    struct block_reply rp;
    n = sys_call((uint64_t)usb, &io, sizeof io, &rp, sizeof rp);
    check(n >= (int64_t)sizeof rp && rp.status == RAT_ENOENT, "I/O to an ejected unit: RAT_ENOENT");
}

/* One block request: its status; data in rp_buf after the reply. */
static int64_t block(int64_t dev, uint32_t op, uint64_t first, uint32_t count, const void *data,
                     uint64_t *blocks)
{
    struct block_request *rq = (struct block_request *)rq_buf;
    rq->op = op;
    rq->count = count;
    rq->first = first;
    uint64_t len = sizeof *rq;
    if (op == BLOCK_WRITE) {
        memcpy(rq_buf + len, data, (size_t)count * BLOCK_SIZE);
        len += (uint64_t)count * BLOCK_SIZE;
    }
    int64_t n = sys_call((uint64_t)dev, rq_buf, len, rp_buf, sizeof rp_buf);
    if (n < (int64_t)sizeof(struct block_reply))
        return n < 0 ? n : RAT_EIO;
    struct block_reply *rp = (struct block_reply *)rp_buf;
    if (blocks)
        *blocks = rp->block_count;
    return rp->status;
}

static int64_t rd(int64_t dev, uint64_t first, uint32_t count, void *out)
{
    int64_t r = block(dev, BLOCK_READ, first, count, NULL, NULL);
    if (r == 0)
        memcpy(out, rp_buf + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return r;
}

/* Sectors 64-79 written with a pattern, read back, put back. */
static void raw(const char *name, const struct usb_unit *u)
{
    static uint8_t old[16 * BLOCK_SIZE], pat[8 * BLOCK_SIZE], back[8 * BLOCK_SIZE];
    char what[96];
    int64_t dev = lookup(name, 5000);
    rat_snprintf(what, sizeof what, "%s is served (%s %s, %u-byte sectors)", name, u->vendor,
                 u->product, u->sector);
    check(dev >= 0, what);
    if (dev < 0)
        return;
    uint64_t blocks = 0;
    int64_t r = block(dev, BLOCK_INFO, 0, 0, NULL, &blocks);
    rat_snprintf(what, sizeof what, "%s: %lu blocks, as xhcid lists", name, blocks);
    check(r == 0 && blocks == u->blocks && blocks > 0, what);
    int ok = rd(dev, 64, 8, old) == 0 && rd(dev, 72, 8, old + 8 * BLOCK_SIZE) == 0;
    check(ok, "reading sectors 64-79");
    if (!ok)
        return;
    for (int i = 0; i < 8 * BLOCK_SIZE; i++)
        pat[i] = (uint8_t)(i * 7 + u->sector);
    ok = block(dev, BLOCK_WRITE, 64, 8, pat, NULL) == 0 && rd(dev, 64, 8, back) == 0 &&
         !memcmp(back, pat, sizeof pat);
    check(ok, "8 sectors written at 64 read back the same");
    /* Three sectors from 77: on a 4096-byte device, part of one. */
    ok = block(dev, BLOCK_WRITE, 77, 3, pat + 1000, NULL) == 0 && rd(dev, 72, 8, back) == 0 &&
         !memcmp(back + 5 * BLOCK_SIZE, pat + 1000, 3 * BLOCK_SIZE) &&
         !memcmp(back, old + 8 * BLOCK_SIZE, 5 * BLOCK_SIZE);
    check(ok, "3 sectors at 77 written, the 5 before them kept");
    ok = block(dev, BLOCK_WRITE, 64, 8, old, NULL) == 0 &&
         block(dev, BLOCK_WRITE, 72, 8, old + 8 * BLOCK_SIZE, NULL) == 0;
    check(ok, "the old data put back");
    check(block(dev, BLOCK_READ, blocks - 1, 2, NULL, NULL) == RAT_EINVAL,
          "a read past the end is refused");
}

/* The partition and the filesystem on the stick with an MBR: mounted by
   usbstor (disks automount) when it came, then ejected. */
static void mounted(int64_t usb, const struct usb_list_reply *l)
{
    static uint8_t mbr[BLOCK_SIZE];
    char disk[8] = "", part_name[12], server[20], what[64];
    int64_t dev = -1;
    int k = 0;
    for (; k < USB_UNITS && dev < 0; k++) {
        rat_snprintf(disk, sizeof disk, "usb%d", k);
        dev = sys_lookup(disk);
        if (dev >= 0 && (rd(dev, 0, 1, mbr) < 0 || mbr[510] != 0x55 || mbr[511] != 0xAA))
            dev = -1;
    }
    check(dev >= 0, "a stick has an MBR");
    if (dev < 0)
        return;
    uint32_t id = 0;                    /* usbK: the K-th present unit, as usbstor named them */
    for (int i = 0, m = 0; i < USB_UNITS; i++)
        if (l->units[i].present && m++ == k - 1)
            id = l->units[i].id;
    const uint8_t *e = mbr + 446;
    uint64_t count = e[12] | (uint64_t)e[13] << 8 | (uint64_t)e[14] << 16 | (uint64_t)e[15] << 24;
    rat_snprintf(part_name, sizeof part_name, "%sp1", disk);
    int64_t part = lookup(part_name, 5000);
    uint64_t blocks = 0;
    rat_snprintf(what, sizeof what, "%s is served, the MBR's size", part_name);
    check(part >= 0 && block(part, BLOCK_INFO, 0, 0, NULL, &blocks) == 0 && blocks == count, what);
    if (part < 0)
        return;

    rat_snprintf(server, sizeof server, "ext2-%s", part_name);
    int found = wait_path("/mnt/usbtest/hello.txt", 1, 30000);
    check(found, "usbstor mounted it at /mnt/usbtest (its label)");
    if (!found)
        return;
    struct fs_stat st;
    static const char hello[] = "hello from a USB stick\n";
    char text[64];
    int64_t h = fs_open("/mnt/usbtest/hello.txt", FS_READ_ACCESS, 0, &st);
    int64_t n = h >= 0 ? fs_read((uint32_t)h, 0, text, sizeof text) : -1;
    if (h >= 0)
        fs_close((uint32_t)h);
    check(n == (int64_t)sizeof hello - 1 && !memcmp(text, hello, sizeof hello - 1),
          "hello.txt reads right");

    static uint8_t data[20 * 1024], again[20 * 1024];
    for (unsigned i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i % 251);
    h = fs_open("/mnt/usbtest/written.bin", FS_CREATE | FS_WRITE_ACCESS | FS_READ_ACCESS, 0644, &st);
    int ok = h >= 0;
    for (uint64_t at = 0; ok && at < sizeof data; at += FS_DATA_MAX)    /* 4 KiB a call */
        ok = fs_write((uint32_t)h, at, data + at, FS_DATA_MAX) == FS_DATA_MAX;
    for (uint64_t at = 0; ok && at < sizeof again; at += FS_DATA_MAX)
        ok = fs_read((uint32_t)h, at, again + at, FS_DATA_MAX) == FS_DATA_MAX;
    ok = ok && !memcmp(data, again, sizeof data);
    if (h >= 0)
        fs_close((uint32_t)h);
    check(ok, "a 20 KiB file written reads back the same");

    h = fs_open("/mnt/usbtest/hello.txt", FS_READ_ACCESS, 0, &st);
    const char *av[] = { "disks", "eject", disk, NULL };
    check(run_wait("/bin/disks", av) != 0 && sys_lookup(server) >= 0,
          "eject is refused while a file is open");
    if (h >= 0)
        fs_close((uint32_t)h);
    ejected(usb, disk, id, server, "/mnt/usbtest/hello.txt");
}

/* The blank stick with 4096-byte sectors: FAT on all of it, no table. */
static void fat_disk(int64_t usb, const struct usb_list_reply *l)
{
    char disk[8] = "";
    uint32_t id = 0;
    for (int i = 0, m = 0; i < USB_UNITS; i++) {
        if (!l->units[i].present)
            continue;
        if (l->units[i].sector == 4096 && l->units[i].blocks) {
            rat_snprintf(disk, sizeof disk, "usb%d", m);
            id = l->units[i].id;
        }
        m++;
    }
    if (!disk[0]) {
        print("usbtest: no 4K stick: FAT on a whole disk skipped\n");
        return;
    }
    const char *mk[] = { "mkfs.fat", "-f", "-L", "USBFAT", disk, NULL };
    check(run_wait("/bin/mkfs.fat", mk) == 0, "mkfs.fat on the whole 4K stick");
    const char *am[] = { "disks", "automount", disk, NULL };
    check(run_wait("/bin/disks", am) == 0, "disks automount mounts it");
    struct fs_statfs sf;
    int ok = fs_statfs("/mnt/USBFAT", &sf) >= 0 && !strcmp(sf.kind, "fat") &&
             !strcmp(sf.device, disk);
    check(ok, "at /mnt/USBFAT, FAT, served from the disk itself");
    if (!ok)
        return;
    static const char text[] = "FAT on a whole stick\n";
    struct fs_stat st;
    int64_t h = fs_open("/mnt/USBFAT/note.txt", FS_CREATE | FS_WRITE_ACCESS | FS_READ_ACCESS,
                        0644, &st);
    char back[32];
    ok = h >= 0 && fs_write((uint32_t)h, 0, text, sizeof text - 1) == sizeof text - 1 &&
         fs_read((uint32_t)h, 0, back, sizeof back) == sizeof text - 1 &&
         !memcmp(back, text, sizeof text - 1);
    if (h >= 0)
        fs_close((uint32_t)h);
    check(ok, "a file written reads back");
    check(fs_stat("/mnt/USBFAT/note.txt", &st) >= 0 && st.uid == 0 && st.gid == 0,
          "owned by root: no one is at the screen");
    char server[20];
    rat_snprintf(server, sizeof server, "fat-%s", disk);
    ejected(usb, disk, id, server, "/mnt/USBFAT/note.txt");
}

static int same_file(const char *a, const char *b)
{
    struct fs_stat sa, sb;
    int64_t ha = fs_open(a, FS_READ_ACCESS, 0, &sa), hb = fs_open(b, FS_READ_ACCESS, 0, &sb);
    int ok = ha >= 0 && hb >= 0 && sa.size == sb.size && sa.size > 0;
    static uint8_t ba[FS_DATA_MAX], bb[FS_DATA_MAX];
    for (uint64_t at = 0; ok && at < sa.size; at += FS_DATA_MAX) {
        int64_t na = fs_read((uint32_t)ha, at, ba, FS_DATA_MAX);
        int64_t nb = fs_read((uint32_t)hb, at, bb, FS_DATA_MAX);
        ok = na > 0 && na == nb && !memcmp(ba, bb, (size_t)na);
    }
    if (ha >= 0)
        fs_close((uint32_t)ha);
    if (hb >= 0)
        fs_close((uint32_t)hb);
    return ok;
}

/* One BLOCK_SCSI command (burn's path to the drive): the reply's status
   (RAT_E* or 0); the answer in *res, IN data in `in`. */
static int64_t scsi(int64_t dev, uint8_t op, uint8_t b1, uint8_t b8, void *in, uint32_t len,
                    struct block_scsi_result *res)
{
    struct { struct block_request rq; struct block_scsi s; } c;
    memset(&c, 0, sizeof c);
    c.rq.op = BLOCK_SCSI;
    c.s.cdb[0] = op;
    c.s.cdb[1] = b1;
    c.s.cdb[8] = b8;
    if (op == 0x12)
        c.s.cdb[4] = (uint8_t)len;      /* INQUIRY: its length in byte 4 */
    c.s.cdb_len = 12;
    c.s.dir = len ? BLOCK_SCSI_IN : BLOCK_SCSI_NONE;
    c.s.len = len;
    static uint8_t r[BLOCK_SCSI_REPLY_MAX];
    int64_t n = sys_call((uint64_t)dev, &c, sizeof c, r, sizeof r);
    const struct block_reply *rp = (const struct block_reply *)r;
    memset(res, 0, sizeof *res);
    if (n < (int64_t)sizeof *rp)
        return n < 0 ? n : RAT_EIO;
    if (rp->status < 0)
        return rp->status;
    memcpy(res, rp + 1, sizeof *res);
    if (len && res->len)
        memcpy(in, r + sizeof *rp + sizeof *res, res->len < len ? res->len : len);
    return 0;
}

/* The drive commands burn sends, on a mounted pressed disc: asking ones
   pass (INQUIRY: a CD/DVD device; GET CONFIGURATION: a ROM profile, the
   ISO), another is refused under isofs's claim; burn info works, and
   burn write is refused (4: mounted). */
static void drive_commands(int64_t dev, const char *name)
{
    char what[96];
    uint8_t b[36];
    struct block_scsi_result res;
    rat_snprintf(what, sizeof what, "BLOCK_SCSI INQUIRY to %s: a CD/DVD device (type 5)", name);
    check(scsi(dev, 0x12, 0, 0, b, 36, &res) == 0 && res.status == 0 && (b[0] & 0x1F) == 5, what);
    int64_t r = scsi(dev, 0x46, 0x02, 8, b, 8, &res);
    uint32_t profile = (uint32_t)b[6] << 8 | b[7];
    rat_snprintf(what, sizeof what, "GET CONFIGURATION: the disc is a ROM (profile %x)", profile);
    check(r == 0 && res.status == 0 && (profile == 0x08 || profile == 0x10), what);
    check(scsi(dev, 0x1E, 0, 0, NULL, 0, &res) == RAT_EBUSY,
          "a command that does more than ask: RAT_EBUSY while mounted");
    const char *info[] = { "burn", "info", name, NULL };
    check(run_wait("/bin/burn", info) == 0, "burn info");
    const char *wr[] = { "burn", "write", name, "/proc/boot/kernel", NULL };
    check(run_wait("/bin/burn", wr) == 4, "burn write on a mounted disc: refused (4)");
}

/* The USB CD drive, with the boot ISO in it. */
static void disc(int64_t usb, const struct usb_list_reply *l)
{
    const struct usb_unit *u = NULL;
    for (int i = 0; i < USB_UNITS; i++)
        if (l->units[i].present && l->units[i].type == USB_TYPE_CDROM)
            u = &l->units[i];
    if (!u) {
        print("usbtest: no USB CD/DVD drive: its checks skipped\n");
        return;
    }
    int64_t cd = lookup("cd4", 5000);
    uint64_t blocks = 0;
    check(cd >= 0 && block(cd, BLOCK_INFO, 0, 0, NULL, &blocks) == 0 && blocks == u->blocks &&
              blocks > 0 && u->sector == 2048,
          "the USB CD drive is cd4: the disc's size, 2048-byte sectors");
    static uint8_t zero[BLOCK_SIZE];
    check(cd >= 0 && block(cd, BLOCK_WRITE, 16, 1, zero, NULL) == RAT_EROFS,
          "a write to the disc: RAT_EROFS");
    check(wait_path("/mnt/LEPTOS/boot/kernel.elf", 1, 8000), "usbstor mounted it at /mnt/LEPTOS");
    struct fs_statfs sf;
    check(fs_statfs("/mnt/LEPTOS", &sf) >= 0 && !strcmp(sf.kind, "iso9660") &&
              !strcmp(sf.device, "cd4"),
          "iso9660, from cd4");
    check(same_file("/mnt/LEPTOS/boot/kernel.elf", "/proc/boot/kernel"),
          "the kernel on the disc reads the same as /proc/boot/kernel");
    drive_commands(cd, "cd4");
    const char *um[] = { "disks", "unmount", "/mnt/LEPTOS", NULL };
    check(run_wait("/bin/disks", um) == 0 && wait_path("/mnt/LEPTOS/boot", 0, 3000),
          "disks unmount /mnt/LEPTOS");
    const char *wr[] = { "burn", "write", "cd4", "/proc/boot/kernel", NULL };
    check(run_wait("/bin/burn", wr) == 3, "burn write on a pressed disc: cannot be written (3)");
    ejected(usb, "cd4", u->id, "iso-cd4", "/mnt/LEPTOS/boot");
}

int main(void)
{
    int64_t usb = lookup("usb", 1000);
    if (usb < 0) {
        print("usbtest: no USB controller: skipped\n");
        return 0;
    }
    /* The sticks are set up before xhcid registers; usbstor names them. */
    static struct usb_list_reply l;
    struct usb_request rq = { .op = USB_LIST };
    int64_t n = sys_call((uint64_t)usb, &rq, sizeof rq, &l, sizeof l);
    int units = 0;
    for (int i = 0; n >= (int64_t)sizeof l && i < USB_UNITS; i++)
        units += l.units[i].present && l.units[i].blocks > 0;
    if (!units) {
        print("usbtest: no USB storage: skipped\n");
        return 0;
    }

    /* xhcid refuses what it must. */
    struct { struct usb_request h; struct block_request b; } io = {
        { .op = USB_IO, .unit = 0, .id = 0 }, { .op = BLOCK_INFO } };
    struct block_reply rp;
    n = sys_call((uint64_t)usb, &io, sizeof io, &rp, sizeof rp);
    check(n >= (int64_t)sizeof rp && rp.status == RAT_ENOENT, "a unit's old id gets RAT_ENOENT");

    /* usbN in the order usbstor met them: the lowest free number, in
       table order at boot. */
    int k = 0;
    for (int i = 0; i < USB_UNITS; i++) {
        if (!l.units[i].present)
            continue;
        if (l.units[i].type == USB_TYPE_CDROM)
            continue;                   /* a drive: cd4, below */
        char name[8];
        rat_snprintf(name, sizeof name, "usb%d", k++);
        if (l.units[i].blocks)
            raw(name, &l.units[i]);
    }
    mounted(usb, &l);
    fat_disk(usb, &l);
    disc(usb, &l);
    rat_printf("usbtest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed",
               checks, failures);
    return failures ? 1 : 0;
}
