/*
 * cdtest - a boot self-test for CD and DVD drives: ahcid's ATAPI path,
 * satacd's block device, the isofs server, and eject.
 *
 * The VirtualBox test machine has its DVD drive on SATA port 0 with the
 * very ISO it booted from in it: so every file on the disc has a twin in
 * /proc/boot (the modules GRUB loaded from it), and the two must be the
 * same bytes. Without a SATA drive (QEMU's is IDE) it is skipped.
 *
 * Checks: ahci lists the drive and the disc; cd0 answers with the disc's
 * size and refuses writes; satacd mounted it at /mnt/LEPTOS (its volume
 * id); statfs says iso9660 on cd0; Rock Ridge names (long, as on the
 * build machine); the kernel and a module read the same as in /proc/boot;
 * listing; read-only (create, mkdir, delete refused with RAT_EROFS); a
 * pack on it verifies (pkg verify); eject is refused while a file is open,
 * then works: unmounted, isofs gone, the drive empty. burn's path
 * (BLOCK_SCSI): INQUIRY and GET CONFIGURATION pass under isofs's claim,
 * other commands do not; burn info works; burn write is refused on a
 * mounted disc (4) and in an empty drive (2).
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include <rat/ahci.h>

#define AT "/mnt/LEPTOS"

static int failures, checks;

static void check(int ok, const char *what)
{
    rat_printf("cdtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok)
        failures++;
}

/* Run a program to its end: its exit code. */
static int64_t run(const char *path, const char *const *av)
{
    static char args[160];
    size_t a = 0;
    uint64_t argc = 0;
    for (; av[argc]; argc++) {
        size_t len = strlen(av[argc]) + 1;
        if (a + len > sizeof args)
            return RAT_EINVAL;
        memcpy(args + a, av[argc], len);
        a += len;
    }
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t len = (st.size + 4095) & ~4095ull, got = 0;
    int64_t mem = sys_mmap(0, len);
    while (mem > 0 && got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, (uint8_t *)mem + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    if (mem < 0)
        return mem;
    int64_t pid = got == st.size ? sys_spawn_args((void *)mem, st.size, av[0], args, a, argc)
                                 : RAT_EIO;
    sys_munmap((uint64_t)mem, len);
    return pid < 0 ? pid : sys_wait((uint64_t)pid);
}

/* Do the two files hold the same bytes? */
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

static int64_t blocks_of(int64_t dev)
{
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp);
    return n < (int64_t)sizeof rp || rp.status < 0 ? -1 : (int64_t)rp.block_count;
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
    check(run("/bin/burn", info) == 0, "burn info");
    const char *wr[] = { "burn", "write", name, "/proc/boot/kernel", NULL };
    check(run("/bin/burn", wr) == 4, "burn write on a mounted disc: refused (4)");
}

int main(void)
{
    int64_t ahci = sys_lookup(AHCI_NAME);
    static struct ahci_list_reply l;
    struct ahci_request rq = { .op = AHCI_LIST };
    int64_t n = ahci < 0 ? -1 : sys_call((uint64_t)ahci, &rq, sizeof rq, &l, sizeof l);
    if (n < (int64_t)sizeof l || !l.drives[0].present) {
        print("cdtest: no SATA CD/DVD drive: skipped\n");
        return 0;
    }
    char what[96];
    rat_snprintf(what, sizeof what, "ahci lists the drive '%s' with a disc of %lu MiB",
                 l.drives[0].model, l.drives[0].blocks / 2048);
    check(l.drives[0].blocks > 0, what);

    int64_t cd = -1;
    for (int t = 0; t < 100 && cd < 0; t++) {
        cd = sys_lookup("cd0");
        if (cd < 0)
            sys_sleep(100);
    }
    check(cd >= 0 && blocks_of(cd) == (int64_t)l.drives[0].blocks, "cd0 is served, the disc's size");
    {
        static uint8_t w[sizeof(struct block_request) + BLOCK_SIZE];
        struct block_request *b = (struct block_request *)w;
        b->op = BLOCK_WRITE;
        b->count = 1;
        b->first = 100;
        struct block_reply rp;
        n = sys_call((uint64_t)cd, w, sizeof w, &rp, sizeof rp);
        check(n >= (int64_t)sizeof rp && rp.status == RAT_EROFS, "a write to the disc: RAT_EROFS");
    }

    struct fs_stat st;
    int found = 0;
    for (int t = 0; t < 300 && !found; t++) {
        found = fs_stat(AT "/boot/kernel.elf", &st) >= 0;
        if (!found)
            sys_sleep(100);
    }
    check(found, "satacd mounted it at " AT " (its volume id)");
    if (!found)
        goto out;
    struct fs_statfs sf;
    check(fs_statfs(AT, &sf) >= 0 && !strcmp(sf.kind, "iso9660") && !strcmp(sf.device, "cd0"),
          "statfs: iso9660 on cd0");
    check(fs_stat(AT "/boot/packs/archives.lapp", &st) >= 0 && st.type == FS_TYPE_FILE,
          "a Rock Ridge name: boot/packs/archives.lapp (not ARCHIVES.LAP)");
    check(same_file(AT "/boot/kernel.elf", "/proc/boot/kernel"),
          "boot/kernel.elf reads the same as /proc/boot/kernel");
    check(same_file(AT "/boot/xhcid.elf", "/proc/boot/xhcid"),
          "boot/xhcid.elf reads the same as /proc/boot/xhcid");

    int64_t h = fs_open(AT "/boot", FS_READ_ACCESS, 0, &st);
    int kernel = 0, packs = 0, entries = 0;
    char name[FS_NAME_MAX];
    struct fs_stat es;
    for (int64_t i = 0; h >= 0 && (i = fs_list((uint32_t)h, (uint64_t)i, name, &es)) >= 0; i++) {
        entries++;
        kernel |= !strcmp(name, "kernel.elf") && es.type == FS_TYPE_FILE;
        packs |= !strcmp(name, "packs") && es.type == FS_TYPE_DIR;
    }
    rat_snprintf(what, sizeof what, "listing boot: %d entries, kernel.elf and packs/ among them",
                 entries);
    check(kernel && packs && entries > 50, what);
    if (h >= 0)
        fs_close((uint32_t)h);

    check(fs_open(AT "/new.txt", FS_CREATE | FS_WRITE_ACCESS, 0644, &st) == RAT_EROFS &&
          fs_open(AT "/boot/kernel.elf", FS_WRITE_ACCESS, 0, &st) == RAT_EROFS &&
          fs_mkdir(AT "/dir", 0755) == RAT_EROFS && fs_delete(AT "/boot/kernel.elf") == RAT_EROFS,
          "read-only: create, write, mkdir, delete get RAT_EROFS");

    drive_commands(cd, "cd0");

    const char *pv[] = { "pkg", "verify", AT "/boot/packs/calc.lapp", NULL };
    check(run("/bin/pkg", pv) == 0, "pkg verify on a pack from the disc");

    h = fs_open(AT "/boot/kernel.elf", FS_READ_ACCESS, 0, &st);
    const char *ej[] = { "disks", "eject", "cd0", NULL };
    check(run("/bin/disks", ej) != 0 && fs_stat(AT "/boot", &st) >= 0,
          "eject is refused while a file on it is open");
    if (h >= 0)
        fs_close((uint32_t)h);
    check(run("/bin/disks", ej) == 0, "disks eject cd0");
    int gone = 0;
    for (int t = 0; t < 50 && !gone; t++) {
        gone = fs_stat(AT "/boot", &st) < 0 && sys_lookup("iso-cd0") < 0;
        if (!gone)
            sys_sleep(100);
    }
    check(gone, "unmounted, its server gone");
    int empty = 0;
    for (int t = 0; t < 100 && !empty; t++) {
        cd = sys_lookup("cd0");
        empty = cd >= 0 && blocks_of(cd) == 0;
        if (!empty)
            sys_sleep(100);
    }
    check(empty, "cd0 is served again, with no disc in");
    const char *wr[] = { "burn", "write", "cd0", "/proc/boot/kernel", NULL };
    check(run("/bin/burn", wr) == 2, "burn write with no disc in: refused (2)");
out:
    rat_printf("cdtest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed", checks,
               failures);
    return failures ? 1 : 0;
}
