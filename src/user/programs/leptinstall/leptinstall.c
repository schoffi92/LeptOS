/*
 * leptinstall - install LeptOS on a disk, so the computer boots it with no
 * ISO or USB stick. Root only.
 *
 *   leptinstall list [--packs] [--lang <ll[_CC]>]
 *       every disk, its size and what it holds; with --packs, a line
 *       "packs" and then what `packs` says (the window reads both at once)
 *   leptinstall packs [--lang <ll[_CC]>]
 *       the application packs that can be installed with the system: name,
 *       version, size and title, in that language if the manifest has it
 *   leptinstall install <disk> [--erase <MiB>] [--packs <a,b,...>|all|none]
 *                              [--name <name>]
 *       make <disk> boot the running system; with --name, the installed
 *       computer's name (/etc/hostname), if its root is laid out now or is
 *       the running one
 *   leptinstall update <disk>
 *       the same, on a disk LeptOS is installed on: its boot files and
 *       GRUB again, from the running system (the root and data stay)
 *
 * The boot files must be of the same LeptOS as the root's programs: on a
 * disk whose root is another version (and not the running one), both refuse
 * and name the disc's System Patcher, sysupgrade, which renews the root
 * first and then runs update with --upgraded.
 *
 * What is installed is what is running: the kernel keeps every file GRUB
 * loaded (the kernel's own among them, /proc/boot), and they are copied
 * into the disk's boot partition with a grub.cfg that loads them again in
 * the same order, with root=<the disk's signature>. Two kinds are left
 * out: the RAM drive ("drive"), whose files the disk's root has already,
 * and the application packs (<name>.lapp), which go into the root.
 *
 * Packs. The ISO's packs are boot modules, and its registry names them
 * there (/proc/boot/<name>.lapp). An installed disk loads none of them:
 * the packs chosen (--packs; without it, all but the test packs, "tests" and "greet") are copied into
 * the root's /var/lib/pkg, as pkg install does, and the others are left
 * out, so the disk's RAM holds no app nobody wanted. Each one is checked
 * first (pkg verify: signed by a trusted key). If the disk's root is the
 * running one (a disk diskinit laid out, or LeptOS's, booted from the ISO),
 * this is done through pkg and regd, live; with --erase it goes into the
 * new root as it is made. Packs installed with pkg otherwise are left
 * alone. update keeps the packs the root has, moving any still named in
 * /proc/boot (a disk installed before this) into /var/lib/pkg.
 *
 * The disk's layout is lib/install's, version 3: a GPT with partition 1
 * the RatFS root, 2 ext2 data, 3 the boot partition (ext2 LEPTBOOT), 4 the
 * EFI System Partition (FAT32, GRUB for UEFI as EFI/BOOT/BOOTX64.EFI) and 5
 * the BIOS boot partition (GRUB's core.img; boot.img's code in the
 * protective MBR). It starts with UEFI or with a BIOS; for UEFI, Secure Boot
 * must be off, as our GRUB is not signed. Updating writes partitions 3 and
 * 4 and both GRUBs anew.
 *
 * A disk of version 2 (an MBR: the same partitions 1-3, core.img in the
 * sectors before partition 1) is still installed on and updated as it is,
 * and starts with a BIOS only. install --erase <its MiB> lays it out anew
 * as version 3: its root and data are lost, and it must not be the running
 * system's disk.
 *
 * A disk booted from the ISO is laid out at once if it is blank (diskinit),
 * boot partition included: then install only fills the boot partition and
 * writes GRUB; the root keeps what is on it. Any other disk -- someone
 * else's, or LeptOS's from before the boot partition -- is erased and laid
 * out again, with the RAM drive's files as the new root, but only with
 * --erase <its size in MiB>, as proof that the right disk was meant. A disk
 * the running system uses cannot be erased: start LeptOS "from RAM, disks
 * untouched" (root=ram, an ISO entry) first.
 *
 * While it erases and lays the disk out, it holds the whole disk's claim
 * (BLOCK_CLAIM), so nothing else writes to it meanwhile, and gives it up
 * after (BLOCK_RELEASE). What is mounted from it is unmounted before. The boot partition is then filled through
 * diskpart and an ext2fs of our own, like any volume. Sector 0 comes last
 * each time: an interrupted erase leaves a blank-reading disk, an
 * interrupted update a disk that boots as before or not at all, but whose
 * root and data are untouched.
 *
 * Output: the console, as every native program's, and the terminal it was
 * started on, if sudo gave it one (RAT_FDS=0p<handle> in its environment,
 * as for a POSIX program): the "Install LeptOS" window runs it that way and
 * shows what it says.
 */

#include "rat.h"
#include "fs.h"
#include "ext2/ext2fmt.h"
#include "ratfs/ratfs_lib.h"
#include "install/install.h"
#include "fat32/fat32.h"
#include <rat/block.h>
#include <rat/mount.h>
#include <rat/ratfs.h>
#include <rat/rtc.h>
#include "pty_client.h"
#include "machineid.h"
#include "hostname.h"
#include "users.h"
#include "blkprobe.h"
#include <rat/reg.h>
#include <stdarg.h>

#define CHUNK     BLOCK_MAX_PER_REQUEST     /* sectors per request */
#define P1_SPARE  (16 * INST_MIB)           /* room beyond the drive's files */
#define GRUB_DIR  "/usr/lib/grub/i386-pc"
#define GRUB_EFI  "/usr/lib/grub/x86_64-efi/BOOTX64.EFI"
#define ESP_FILE  "EFI/BOOT/BOOTX64.EFI"         /* the removable-media path */
#define BOOT_DEV  "instboot"                /* diskpart's name for the boot partition */
#define BOOT_FS   "instbootfs"              /* and our ext2fs's */

/* Every disk the kernel may start a driver for (main.c, start_ahci and
   start_nvme). */
static const char *const disks[] = { "sata0", "sata1", "sata2", "sata3", "sata4", "sata5",
                                     "sata6", "sata7", "nvme0", "nvme1", "nvme2", "nvme3" };

/* ------------------------------------------------------------------------ */
/* Output                                                                   */
/* ------------------------------------------------------------------------ */

static int64_t out_pty = -1;            /* the terminal's handle, if any */

static void say(const char *fmt, ...)
{
    static char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = rat_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n >= (int)sizeof buf)
        n = (int)sizeof buf - 1;
    print(buf);
    if (out_pty >= 0)
        pty_write((uint32_t)out_pty, buf, (size_t)n);
}

/* RAT_FDS=0p<handle>...: stdin (and so the terminal) is pty <handle>. */
static void find_pty(char **envp)
{
    for (; envp && *envp; envp++) {
        const char *e = *envp;
        if (memcmp(e, "RAT_FDS=0p", 10) != 0)
            continue;
        int64_t h = 0;
        int digits = 0;
        for (e += 10; *e >= '0' && *e <= '9'; e++, digits++)
            h = h * 10 + (*e - '0');
        if (digits)
            out_pty = h;
        return;
    }
}

/* ------------------------------------------------------------------------ */
/* Block devices                                                            */
/* ------------------------------------------------------------------------ */

static int dev_info(uint64_t dev, uint64_t *count)
{
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
        return -1;
    *count = rp.block_count;
    return 0;
}

static int dev_read(uint64_t dev, uint64_t first, uint32_t n, void *buf)
{
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = first };
    static uint8_t rep[sizeof(struct block_reply) + CHUNK * BLOCK_SIZE];
    if (sys_call(dev, &rq, sizeof rq, rep, sizeof rep) < 0)
        return -1;
    struct block_reply *rp = (struct block_reply *)rep;
    if (rp->status < 0)
        return -1;
    memcpy(buf, rp + 1, (uint64_t)n * BLOCK_SIZE);
    return 0;
}

static int dev_write(uint64_t dev, uint64_t first, uint32_t n, const void *buf)
{
    static uint8_t req[sizeof(struct block_request) + CHUNK * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    rq->op = BLOCK_WRITE;
    rq->count = n;
    rq->first = first;
    memcpy(rq + 1, buf, (uint64_t)n * BLOCK_SIZE);
    struct block_reply rp;
    if (sys_call(dev, req, sizeof(*rq) + (uint64_t)n * BLOCK_SIZE, &rp, sizeof rp) < 0)
        return -1;
    return rp.status < 0 ? -1 : 0;
}

/* Any number of sectors, in requests of CHUNK. */
static int dev_write_all(uint64_t dev, uint64_t first, uint64_t n, const uint8_t *buf)
{
    for (uint64_t done = 0; done < n; ) {
        uint32_t k = n - done < CHUNK ? (uint32_t)(n - done) : CHUNK;
        if (dev_write(dev, first + done, k, buf + done * BLOCK_SIZE) < 0)
            return -1;
        done += k;
    }
    return 0;
}

static int64_t find(const char *name, int tries)
{
    int64_t d = sys_lookup(name);
    for (int t = 0; d < 0 && t < tries; t++) {
        sys_sleep(10);
        d = sys_lookup(name);
    }
    return d;
}

/* ------------------------------------------------------------------------ */
/* What a disk holds                                                        */
/* ------------------------------------------------------------------------ */

/* LEPTOS: version 3 (GPT, every partition there); LEPTOS_V2: an MBR with
   a boot partition. Both are installed on keeping their files. */
enum state { BLANK, LEPTOS, LEPTOS_V2, LEPTOS_GPT_PART, LEPTOS_V1, LEPTOS_FLAT, OTHER };

static uint8_t mbr[BLOCK_SIZE];
static uint32_t disk_signature;         /* of the disk disk_state read */
static uint64_t state_dev;
static const char *disk_fs;             /* a filesystem on all of it, or NULL */

static int state_read(void *ctx, uint64_t first, uint32_t n, void *buf)
{
    (void)ctx;
    return dev_read(state_dev, first, n, buf);
}

static enum state disk_state(uint64_t dev, struct inst_layout *l)
{
    memset(l, 0, sizeof *l);
    disk_signature = 0;
    disk_fs = NULL;
    uint64_t sectors;
    if (dev_read(dev, 0, 1, mbr) < 0 || dev_info(dev, &sectors) < 0)
        return OTHER;
    if (memcmp(mbr, RATFS_MAGIC, 8) == 0)
        return LEPTOS_FLAT;
    state_dev = dev;
    int v = inst_read_layout(state_read, NULL, sectors, l, &disk_signature);
    if (v == 3)
        return l->boot && l->esp && l->bios ? LEPTOS : LEPTOS_GPT_PART;
    if (v == 2)
        return l->boot ? LEPTOS_V2 : LEPTOS_V1;
    disk_fs = blk_known(state_read, NULL, sectors);
    return !disk_fs && blk_zero(state_read, NULL, sectors, BLK_START) == 1 ? BLANK : OTHER;
}

/* What a disk holds, in words, from the sector 0 disk_state read. The
   "Install LeptOS" window reads these: LeptOS ones it keeps start with
   "LeptOS (GPT" or "LeptOS (MBR". */
static const char *state_text(enum state s)
{
    static char t[96];
    switch (s) {
    case BLANK:       return "blank";
    case LEPTOS:      return "LeptOS (GPT: starts with UEFI or a BIOS)";
    case LEPTOS_V2:   return "LeptOS (MBR: starts with a BIOS only)";
    case LEPTOS_GPT_PART: return "LeptOS without boot partitions (the disk was small)";
    case LEPTOS_V1:   return "LeptOS from before the installer (no boot partition)";
    case LEPTOS_FLAT: return "LeptOS without partitions";
    case OTHER:
        break;
    }
    if (disk_fs) {
        rat_snprintf(t, sizeof t, "something else (%s on all of it)", disk_fs);
        return t;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA)
        return "something else (no partition table)";
    if (mbr[446 + 4] == 0xEE)
        return "something else (GPT partitions)";
    int n = rat_snprintf(t, sizeof t, "something else: partitions of type");
    int any = 0;
    for (int i = 0; i < 4; i++)
        if (mbr[446 + 16 * i + 4] && n < (int)sizeof t) {
            n += rat_snprintf(t + n, sizeof t - (uint64_t)n, " %02x", mbr[446 + 16 * i + 4]);
            any = 1;
        }
    if (!any && n < (int)sizeof t)
        rat_snprintf(t + n, sizeof t - (uint64_t)n, " (none)");
    return t;
}

/* Is it the disk the running system uses (its root, its data)? */
static int system_disk(uint64_t dev)
{
    int64_t d = sys_lookup("disk");
    return d >= 0 && (uint64_t)d == dev;
}

/* ... and is its root the running one? Not if the disc's system runs from
   memory because the disk's is older (fs.c). */
static int root_runs_from(uint64_t dev)
{
    struct fs_statfs st;
    return system_disk(dev) && fs_statfs("/", &st) >= 0 && strcmp(st.device, "drive") != 0;
}

static int cmd_list(void)
{
    int n = 0;
    for (unsigned i = 0; i < sizeof disks / sizeof disks[0]; i++) {
        int64_t d = sys_lookup(disks[i]);
        uint64_t sectors;
        if (d < 0 || dev_info((uint64_t)d, &sectors) < 0)
            continue;
        struct inst_layout l;
        enum state s = disk_state((uint64_t)d, &l);
        say("%s %8lu MiB  %s%s\n", disks[i], (unsigned long)(sectors / INST_MIB),
            state_text(s), system_disk((uint64_t)d) ? "; in use" : "");
        n++;
    }
    if (!n)
        say("leptinstall: no disks (SATA and NVMe are served)\n");
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Programs                                                                 */
/* ------------------------------------------------------------------------ */

/* Start program `path` with argv[0..argc); wait for it if `wait` (its exit
   code), else its pid. */
static int64_t run(const char *path, const char *const *argv, int argc, int wait)
{
    static char args[256];
    uint64_t size = 0;
    for (int i = 0; i < argc; i++) {
        uint64_t len = strlen(argv[i]) + 1;
        if (size + len > sizeof args)
            return RAT_EINVAL;
        memcpy(args + size, argv[i], len);
        size += len;
    }
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t len = (st.size + 4095) & ~4095ull;
    int64_t mem = sys_mmap(0, len);
    if (mem < 0) {
        fs_close((uint32_t)h);
        return mem;
    }
    uint64_t got = 0;
    while (got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, (uint8_t *)mem + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    int64_t pid = got == st.size ? sys_spawn_args((void *)mem, st.size, argv[0], args, size,
                                                   (uint64_t)argc)
                                 : RAT_EIO;
    sys_munmap((uint64_t)mem, len);
    if (pid < 0 || !wait)
        return pid;
    return sys_wait((uint64_t)pid);
}

static void stop(int64_t pid)
{
    if (pid > 0) {
        sys_kill((uint64_t)pid);
        sys_wait((uint64_t)pid);
    }
}

/* ------------------------------------------------------------------------ */
/* Formatting                                                               */
/* ------------------------------------------------------------------------ */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static uint32_t wall_time(void)
{
    int64_t rtc = sys_lookup("rtc");
    struct rtc_time t;
    if (rtc < 0 || sys_call((uint64_t)rtc, "t", 1, &t, sizeof t) != (int64_t)sizeof t ||
        t.year < 1970 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31)
        return 0;
    return (uint32_t)(days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 +
                      t.minute * 60 + t.second);
}

struct ext2_target {
    uint64_t dev, lba;
};

static int ext2_write(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    const struct ext2_target *t = ctx;
    return dev_write(t->dev, t->lba + offset / BLOCK_SIZE, len / BLOCK_SIZE, data);
}

/* An empty ext2 of `sectors` at sector `lba` of `dev`. */
static int format_ext2(uint64_t dev, uint64_t lba, uint64_t sectors, const char *label,
                       uint32_t reserved)
{
    struct ext2_target t = { dev, lba };
    struct ext2fmt_dev d = { .ctx = &t, .bytes = sectors * BLOCK_SIZE, .write = ext2_write };
    struct ext2fmt_opts o = { .reserved_percent = reserved, .now = wall_time() };
    for (int i = 0; label[i] && i < (int)sizeof o.label - 1; i++)
        o.label[i] = label[i];
    sys_getrandom(o.uuid, sizeof o.uuid);
    o.uuid[6] = (uint8_t)((o.uuid[6] & 0x0F) | 0x40);
    o.uuid[8] = (uint8_t)((o.uuid[8] & 0x3F) | 0x80);
    sys_getrandom(o.hash_seed, sizeof o.hash_seed);
    struct ext2fmt_result r;
    if (ext2fmt_format(&d, &o, &r) < 0) {
        say("leptinstall: formatting '%s' failed\n", label);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Packs: the boot modules named <name>.lapp                                */
/* ------------------------------------------------------------------------ */

#define MAX_PACKS 64
#define BOOT_PREFIX "/proc/boot/"

static struct pack {
    char module[32];            /* its boot module's name: <name>.lapp */
    uint64_t index, size;
    char name[REG_NAME_MAX], version[REG_VERSION_MAX], type[REG_TYPE_MAX];
    char title[64];
    int chosen;
} packs[MAX_PACKS];
static int npacks;

static uint8_t data[RAT_BOOT_READ_MAX];     /* boot module bytes, in pieces */
static uint8_t cdir[65536];                 /* a pack's zip central directory */
static char manifest[16384];               /* tests.lapp's is 7 KiB */

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (rd16(p + 2) << 16); }

/* Bytes [off, off+len) of boot module `index` into buf; 0, or -1. */
static int module_read(uint64_t index, uint64_t off, void *buf, uint64_t len)
{
    uint8_t *b = buf;
    while (len) {
        uint64_t k = len < RAT_BOOT_READ_MAX ? len : RAT_BOOT_READ_MAX;
        struct rat_boot_module q = { .index = index, .offset = off, .buffer = (uint64_t)b,
                                     .length = k };
        int64_t n = sys_boot_module(&q);
        if (n <= 0)
            return -1;
        b += n;
        off += (uint64_t)n;
        len -= (uint64_t)n;
    }
    return 0;
}

/* A pack's manifest.json, 0-terminated, into manifest[]: a zip's entry,
   stored (mkpack stores it), found through the central directory at the
   end. 0, or -1. */
static int read_manifest(const struct pack *p)
{
    uint8_t end[22];
    if (p->size < 22 || module_read(p->index, p->size - 22, end, 22) < 0 ||
        rd32(end) != 0x06054b50)
        return -1;
    uint32_t cd_size = rd32(end + 12), cd_off = rd32(end + 16);
    if (cd_size > sizeof cdir || (uint64_t)cd_off + cd_size > p->size ||
        module_read(p->index, cd_off, cdir, cd_size) < 0)
        return -1;
    for (uint32_t at = 0; at + 46 <= cd_size; ) {
        const uint8_t *e = cdir + at;
        if (rd32(e) != 0x02014b50)
            return -1;
        uint32_t nlen = rd16(e + 28), next = 46 + nlen + rd16(e + 30) + rd16(e + 32);
        if (at + 46 + nlen > cd_size)
            return -1;
        if (nlen == 13 && memcmp(e + 46, "manifest.json", 13) == 0) {
            uint32_t size = rd32(e + 24), lho = rd32(e + 42);
            uint8_t lh[30];
            if (rd16(e + 10) != 0 || size >= sizeof manifest ||
                module_read(p->index, lho, lh, 30) < 0 || rd32(lh) != 0x04034b50)
                return -1;
            uint64_t start = (uint64_t)lho + 30 + rd16(lh + 26) + rd16(lh + 28);
            if (start + size > p->size || module_read(p->index, start, manifest, size) < 0)
                return -1;
            manifest[size] = '\0';
            return 0;
        }
        at += next;
    }
    return -1;
}

/* "key": "value" out of the manifest (the first such key: the top-level
   fields come first), as pkg reads it. Its length, or 0. */
static int manifest_field(const char *key, char *out, uint64_t cap)
{
    uint64_t kl = strlen(key);
    for (const char *p = manifest; *p; p++) {
        if (p[0] != '"' || memcmp(p + 1, key, kl) != 0 || p[1 + kl] != '"')
            continue;
        const char *v = p + 2 + kl;
        while (*v == ' ' || *v == '\t' || *v == ':')
            v++;
        if (*v++ != '"')
            return 0;
        uint64_t n = 0;
        while (v[n] && v[n] != '"' && n + 1 < cap) {
            out[n] = v[n];
            n++;
        }
        out[n] = '\0';
        return (int)n;
    }
    return 0;
}

static int is_pack_module(const char *name)
{
    uint64_t n = strlen(name);
    return n > 5 && strcmp(name + n - 5, ".lapp") == 0;
}

static const char *title_lang;      /* --lang: hu_HU, hu, ... or NULL */

/* The manifest's title in `title_lang`: title[hu_HU], then title[hu],
   then title. */
static void pack_title(struct pack *p)
{
    char key[32];
    if (title_lang && title_lang[0] && strlen(title_lang) < 16) {
        rat_snprintf(key, sizeof key, "title[%s]", title_lang);
        if (manifest_field(key, p->title, sizeof p->title))
            return;
        uint64_t n = 0;
        while (title_lang[n] && title_lang[n] != '_')
            n++;
        if (title_lang[n]) {
            memcpy(key, "title[", 6);
            memcpy(key + 6, title_lang, n);
            key[6 + n] = ']';
            key[7 + n] = '\0';
            if (manifest_field(key, p->title, sizeof p->title))
                return;
        }
    }
    if (!manifest_field("title", p->title, sizeof p->title))
        memcpy(p->title, p->name, sizeof p->name);
}

/* Every pack among the boot modules, with what its manifest says. */
static void load_packs(void)
{
    npacks = 0;
    for (uint64_t i = 0; npacks < MAX_PACKS; i++) {
        struct rat_boot_module m = { .index = i };
        int64_t r = sys_boot_module(&m);
        if (r == RAT_ENOENT)
            break;
        m.name[31] = '\0';
        if (r < 0 || !is_pack_module(m.name))
            continue;
        struct pack *p = &packs[npacks];
        memset(p, 0, sizeof *p);
        memcpy(p->module, m.name, 32);
        p->index = i;
        p->size = m.size;
        if (read_manifest(p) < 0 || !manifest_field("name", p->name, sizeof p->name) ||
            !manifest_field("version", p->version, sizeof p->version) ||
            !manifest_field("type", p->type, sizeof p->type)) {
            say("leptinstall: boot module %s is not a pack (no manifest): left out\n", m.name);
            continue;
        }
        pack_title(p);
        npacks++;
    }
}

/* s into out at `at`, then spaces up to `width`, one at least (rat_snprintf
   has no field widths; the window splits the line at spaces). The new end. */
static uint64_t column(char *out, uint64_t cap, uint64_t at, const char *s, uint64_t width)
{
    uint64_t start = at;
    for (; *s && at + 1 < cap; s++)
        out[at++] = *s;
    uint64_t len = at - start;
    uint64_t pad = !width ? 0 : len < width ? width - len : 1;
    while (pad-- && at + 1 < cap)
        out[at++] = ' ';
    out[at] = '\0';
    return at;
}

/* One line a pack: name, version, size in KiB, title (the rest of the
   line). The "Install LeptOS" window reads these. */
static int cmd_packs(void)
{
    load_packs();
    if (!npacks)
        say("leptinstall: no packs come with this system (it was not started from the ISO)\n");
    for (int i = 0; i < npacks; i++) {
        char line[160], kib[24];
        rat_snprintf(kib, sizeof kib, "%lu KiB", (unsigned long)((packs[i].size + 1023) / 1024));
        uint64_t at = column(line, sizeof line, 0, packs[i].name, 11);
        at = column(line, sizeof line, at, packs[i].version, 9);
        at = column(line, sizeof line, at, kib, 12);
        column(line, sizeof line, at, packs[i].title, 0);
        say("%s\n", line);
    }
    return 0;
}

/* The packs only the self-tests use: Tests, and Greet (a tiny app the boot
   tests start to check the app runner). Not installed unless asked for. */
static int test_pack(const char *name)
{
    return strcmp(name, "tests") == 0 || strcmp(name, "greet") == 0;
}

/* Which packs to install: spec is "all", "none" or names with commas;
   NULL is the default, every pack but the test ones. 0, or -1 for a name that
   is not one of them. */
static int choose_packs(const char *spec)
{
    int all = spec && strcmp(spec, "all") == 0;
    for (int i = 0; i < npacks; i++)
        packs[i].chosen = all || (!spec && !test_pack(packs[i].name));
    if (!spec || all || strcmp(spec, "none") == 0)
        return 0;
    for (const char *t = spec; *t; ) {
        uint64_t n = 0;
        while (t[n] && t[n] != ',')
            n++;
        int found = 0;
        for (int i = 0; i < npacks; i++)
            if (strlen(packs[i].name) == n && memcmp(packs[i].name, t, n) == 0)
                packs[i].chosen = found = 1;
        if (!found && n) {
            char bad[REG_NAME_MAX];
            uint64_t k = n < sizeof bad ? n : sizeof bad - 1;
            memcpy(bad, t, k);
            bad[k] = '\0';
            say("leptinstall: no pack '%s' comes with this system (leptinstall packs lists "
                "them)\n", bad);
            return -1;
        }
        t += n;
        if (*t == ',')
            t++;
    }
    return 0;
}

static uint64_t chosen_bytes(void)
{
    uint64_t sum = 0;
    for (int i = 0; i < npacks; i++)
        if (packs[i].chosen)
            sum += (packs[i].size + 4095) & ~4095ull;
    return sum;
}

static int64_t run(const char *path, const char *const *argv, int argc, int wait);

/* pkg <cmd> <arg>: its exit code. */
static int64_t pkg(const char *cmd, const char *arg)
{
    const char *argv[3] = { "pkg", cmd, arg };
    return run("/bin/pkg", argv, 3, 1);
}

static void module_path(const struct pack *p, char *out, uint64_t n)
{
    rat_snprintf(out, n, BOOT_PREFIX "%s", p->module);
}

/* Check every chosen pack as pkg install would, before anything changes. */
static int verify_chosen(void)
{
    for (int i = 0; i < npacks; i++) {
        if (!packs[i].chosen)
            continue;
        char path[64];
        module_path(&packs[i], path, sizeof path);
        int64_t r = pkg("verify", path);
        if (r != 0) {
            say("leptinstall: pack %s does not check out (pkg verify %s: %ld); nothing was "
                "changed\n", packs[i].name, path, (long)r);
            return -1;
        }
    }
    return 0;
}

static int from_boot(const char *packfile)
{
    return memcmp(packfile, BOOT_PREFIX, sizeof BOOT_PREFIX - 1) == 0;
}

/* The disk's root is the running system's: through pkg and regd. A chosen
   pack still named in /proc/boot (or not installed) is installed into
   /var/lib/pkg; one not chosen and named in /proc/boot is removed. With
   `keep`, the choice is what the registry has. Then any entry left in
   /proc/boot (its module is not here) is removed too: the disk will not
   load it. */
static int packs_live(int keep)
{
    int64_t regd = find("regd", 300);
    if (regd < 0) {
        say("leptinstall: the registry (regd) is not running\n");
        return -1;
    }
    struct reg_request rq;
    struct reg_reply rp;
    for (int i = 0; i < npacks; i++) {
        struct pack *p = &packs[i];
        memset(&rq, 0, sizeof rq);
        rq.op = REG_LOOKUP;
        memcpy(rq.name, p->name, sizeof rq.name);
        int have = sys_call((uint64_t)regd, &rq, sizeof rq, &rp, sizeof rp) >= 0 &&
                   rp.status >= 0;
        int boot = have && from_boot(rp.entry.pack);
        int want = keep ? boot : p->chosen;
        if (want && (!have || boot)) {
            char path[64];
            module_path(p, path, sizeof path);
            int64_t r = pkg("install", path);
            if (r != 0) {
                say("leptinstall: installing pack %s failed (pkg install %s: %ld)\n", p->name,
                    path, (long)r);
                return -1;
            }
            say("leptinstall: pack %s %s: into /var/lib/pkg\n", p->name, p->version);
        } else if (!want && boot) {
            pkg("remove", p->name);
            say("leptinstall: pack %s: left out\n", p->name);
        }
    }
    static char stale[REG_MAX][REG_NAME_MAX];
    int nstale = 0;
    for (uint32_t i = 0; nstale < REG_MAX; i++) {
        memset(&rq, 0, sizeof rq);
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
            break;
        if (from_boot(rp.entry.pack))
            memcpy(stale[nstale++], rp.entry.name, REG_NAME_MAX);
    }
    for (int i = 0; i < nstale; i++) {
        pkg("remove", stale[i]);
        say("leptinstall: pack %s: left out (it is not among the boot modules)\n", stale[i]);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Erasing: the child, holding the claim                                    */
/* ------------------------------------------------------------------------ */

static uint64_t dst, src_dev;
static struct ratfs_vol drive;
static struct ratfs_build root;
static uint8_t copy_buf[32768];
static uint64_t p1_lba;

static int drive_read(void *ctx, uint64_t sector, uint32_t n, void *b)
{
    (void)ctx;
    return dev_read(src_dev, sector, n, b);
}

static int no_write(void *ctx, uint64_t sector, uint32_t n, const void *b)
{
    (void)ctx; (void)sector; (void)n; (void)b;
    return -1;
}

static int p1_read(void *ctx, uint64_t sector, uint32_t n, void *b)
{
    (void)ctx;
    return dev_read(dst, p1_lba + sector, n, b);
}

static int p1_write(void *ctx, uint64_t sector, uint32_t n, const void *b)
{
    (void)ctx;
    return dev_write(dst, p1_lba + sector, n, b);
}

static int gpt_write(void *ctx, uint64_t sector, uint32_t n, void *b)
{
    (void)ctx;
    return dev_write_all(dst, sector, n, b);
}

/* The new root's packs: the RAM drive's registry is left out of the copy
   and written anew here, without the entries in /proc/boot, with the
   chosen packs, whose files follow into /var/lib/pkg. */
static char regtext[8192];

static int64_t drive_registry(void)
{
    static const char *const parts[] = { "var", "lib", "pkg", "registry" };
    int64_t n = RATFS_ROOT;
    for (int i = 0; i < 4 && n > 0; i++)
        n = ratfs_lookup(&drive, (uint32_t)n, parts[i]);   /* 0: no such name */
    return n;
}

/* A file of the live system's /etc (its inode on the drive; 0: none) to be
   left out of the copy, as the installed system gets its own. */
static uint32_t drive_etc(const char *file)
{
    int64_t n = ratfs_lookup(&drive, RATFS_ROOT, "etc");
    if (n > 0)
        n = ratfs_lookup(&drive, (uint32_t)n, file);
    return n > 0 ? (uint32_t)n : 0;
}

/* /etc/<file> in the new root, root's. */
static int add_etc(const char *file, uint32_t mode, const char *text, uint64_t len)
{
    int64_t etc = ratfs_fmt_lookup(&root, RATFS_ROOT, "etc");
    if (etc <= 0)
        return etc < 0 ? (int)etc : RATFS_E_INVAL;
    int64_t f = ratfs_fmt_create(&root, (uint32_t)etc, file, RATFS_FILE, mode, 0, 0);
    return f < 0 ? (int)f : ratfs_fmt_append(&root, text, len);
}

/* A fresh /etc/machine-id in the new root (machineid.h), 0444, root's. */
static int add_machine_id(void)
{
    char id[MACHINE_ID_LEN + 1];
    if (machine_id_make(id) < 0)
        return RATFS_E_IO;
    return add_etc("machine-id", 0444, id, MACHINE_ID_LEN);
}

/* --name: what the installed computer is called; NULL: as the live one. */
static const char *new_name;
static char name_line[HOSTNAME_LEN + 2];

/* On a disk whose root is the running one. */
static int name_live(void)
{
    static const char tmp[] = HOSTNAME_PATH ".new";
    uint64_t len = strlen(name_line);
    int64_t h = fs_open(tmp, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    int ok = h >= 0 && fs_truncate((uint32_t)h) >= 0 &&
             fs_write((uint32_t)h, 0, name_line, len) == (int64_t)len;
    if (h >= 0)
        fs_close((uint32_t)h);
    if (!ok || fs_rename(tmp, HOSTNAME_PATH) < 0) {
        say("leptinstall: cannot write " HOSTNAME_PATH "\n");
        return -1;
    }
    say("leptinstall: the computer's name is %s\n", new_name);
    return 0;
}

/* What the first start of the installed system finds, and asks for a
   person's account (lib/users.h). */
static const char first_text[] =
    "The login screen asks for the first account while this file is here.\n";

/* user's line of a shadow file. */
static const char *shadow_line(const char *text, const char *user, uint64_t *len)
{
    uint64_t k = strlen(user);
    for (const char *p = text; *p; ) {
        uint64_t n = 0;
        while (p[n] && p[n] != '\n')
            n++;
        if (n > k && memcmp(p, user, k) == 0 && p[k] == ':') {
            *len = n;
            return p;
        }
        p += n + (p[n] ? 1 : 0);
    }
    return NULL;
}

/* On a disk whose root is the running one: has it still a password that
   came with the disc (the very line, salt and all, of the RAM drive's
   /etc/shadow)? Then nobody made it theirs yet, and the next start asks. A
   system someone uses already keeps its accounts. */
static int first_live(void)
{
    static char ours[4097], disc[4097];
    static struct ratfs_dev dev;
    struct fs_stat st;
    struct ratfs_inode ino;
    uint64_t sectors;
    int64_t s = sys_lookup("drive"), n = -1;
    if (s < 0 || dev_info((uint64_t)s, &sectors) < 0)
        return 0;                   /* not from the disc: nothing to compare with */
    src_dev = (uint64_t)s;
    dev = (struct ratfs_dev){ NULL, sectors, drive_read, no_write };
    uint32_t in = ratfs_open(&drive, &dev) < 0 ? 0 : drive_etc("shadow");
    if (in && ratfs_inode_get(&drive, in, &ino) >= 0)
        n = ratfs_file_read(&drive, &ino, 0, disc, sizeof disc - 1);
    disc[n > 0 ? n : 0] = '\0';
    int64_t h = n > 0 ? fs_open("/etc/shadow", FS_READ_ACCESS, 0, &st) : -1;
    n = h < 0 ? h : fs_read((uint32_t)h, 0, ours, sizeof ours - 1);
    if (h >= 0)
        fs_close((uint32_t)h);
    if (n <= 0) {
        say("leptinstall: cannot compare the accounts with the disc's\n");
        return -1;
    }
    ours[n] = '\0';

    static const char *const users[] = { "jack", "daisy" };
    int same = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t a, b;
        const char *x = shadow_line(ours, users[i], &a), *y = shadow_line(disc, users[i], &b);
        same |= x && y && a == b && memcmp(x, y, a) == 0;
    }
    memset(ours, 0, sizeof ours);
    memset(disc, 0, sizeof disc);
    if (!same)
        return 0;
    h = fs_open(USERS_FIRSTRUN, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    int ok = h >= 0 && fs_write((uint32_t)h, 0, first_text, sizeof first_text - 1) == sizeof first_text - 1;
    if (h >= 0)
        fs_close((uint32_t)h);
    if (!ok) {
        say("leptinstall: cannot write " USERS_FIRSTRUN "\n");
        return -1;
    }
    say("leptinstall: its first start asks for your name and a password\n");
    return 0;
}

static int add_packs(uint32_t reg)
{
    static const char *const parts[] = { "var", "lib", "pkg" };
    int64_t dir = RATFS_ROOT;
    for (int i = 0; i < 3 && dir > 0; i++)
        dir = ratfs_fmt_lookup(&root, (uint32_t)dir, parts[i]);
    struct ratfs_inode ino;
    if (dir <= 0 || ratfs_inode_get(&drive, reg, &ino) < 0)
        return RATFS_E_INVAL;
    static char old[8192];
    uint64_t size = ratfs_size(&ino);
    if (size >= sizeof old || ratfs_file_read(&drive, &ino, 0, old, size) != (int64_t)size)
        return RATFS_E_IO;
    old[size] = '\0';

    uint64_t len = (uint64_t)rat_snprintf(regtext, sizeof regtext,
        "# Installed application packs -- managed by regd and pkg.\n"
        "# <name> <version> <type> <mountpoint> <packfile>\n");
    for (char *line = old; *line; ) {       /* what is not in /proc/boot stays */
        char *nl = line;
        while (*nl && *nl != '\n')
            nl++;
        char *last = nl;
        while (last > line && last[-1] != ' ')
            last--;
        uint64_t n = (uint64_t)(nl - line);
        if (n && line[0] != '#' && !from_boot(last) && len + n + 1 < sizeof regtext) {
            memcpy(regtext + len, line, n);
            len += n;
            regtext[len++] = '\n';
        }
        line = *nl ? nl + 1 : nl;
    }
    int added = 0;
    for (int i = 0; i < npacks; i++) {
        const struct pack *p = &packs[i];
        if (!p->chosen)
            continue;
        int n = rat_snprintf(regtext + len, sizeof regtext - len, "%s %s %s /apps/%s /var/lib/pkg/%s.lapp\n",
                             p->name, p->version, p->type, p->name, p->name);
        if (n < 0 || len + (uint64_t)n >= sizeof regtext)
            return RATFS_E_INVAL;
        len += (uint64_t)n;
    }
    int64_t f = ratfs_fmt_create(&root, (uint32_t)dir, "registry", RATFS_FILE, ino.mode,
                                 ino.uid, ino.gid);
    int r = f < 0 ? (int)f : ratfs_fmt_append(&root, regtext, len);
    for (int i = 0; r >= 0 && i < npacks; i++) {
        const struct pack *p = &packs[i];
        if (!p->chosen)
            continue;
        char file[REG_NAME_MAX + 8];
        rat_snprintf(file, sizeof file, "%s.lapp", p->name);
        int64_t taken = ratfs_fmt_lookup(&root, (uint32_t)dir, file);
        if (taken != 0)
            return taken < 0 ? (int)taken : RATFS_E_EXIST;
        f = ratfs_fmt_create(&root, (uint32_t)dir, file, RATFS_FILE, 0644, 0, 0);
        if (f < 0)
            return (int)f;
        for (uint64_t off = 0; off < p->size && r >= 0; ) {
            uint64_t k = p->size - off < sizeof data ? p->size - off : sizeof data;
            if (module_read(p->index, off, data, k) < 0)
                return RATFS_E_IO;
            r = ratfs_fmt_append(&root, data, k);
            off += k;
        }
        added++;
    }
    if (r >= 0)
        say("leptinstall: partition 1: %d pack(s) in /var/lib/pkg\n", added);
    return r;
}

/* Lay the disk out anew, holding its claim. 0, or 1. */
static int layout_claimed(const char *name);

/* Nothing may use the disk's old partitions once they are gone. What is
   mounted from it (a second disk's volumes are, at boot) is unmounted, and
   the diskparts end; open files or a running check refuse the layout. */
static int free_partitions(const char *name)
{
    const struct mount_entry *m;
    for (int tries = 0; (m = blk_mounted(name)) != NULL; tries++) {
        char server[RAT_NAME_MAX];
        rat_snprintf(server, sizeof server, "%s", m->server);
        int64_t r = tries < 16 && strcmp(m->at, "/") != 0 ? fs_shutdown(server) : RAT_EBUSY;
        for (int t = 0; r >= 0 && t < 500 && sys_lookup(server) >= 0; t++)
            sys_sleep(10);
        if (r < 0) {
            say("leptinstall: %s is mounted from %s and cannot be unmounted%s\n", m->at, name,
                r == RAT_EBUSY ? ": close the programs that have files open on it" : "");
            return -1;
        }
        say("leptinstall: unmounted a volume of %s\n", name);
    }
    for (int n = 1; n <= 128; n++) {
        char part[RAT_NAME_MAX];
        rat_snprintf(part, sizeof part, "%sp%d", name, n);
        int64_t p = sys_lookup(part);
        if (p < 0)
            continue;
        struct block_request rq = { .op = BLOCK_CLAIM };
        struct block_reply rp;
        if (sys_call((uint64_t)p, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == RAT_EBUSY) {
            say("leptinstall: %s is in use (a filesystem or a check)\n", part);
            return -1;
        }
        sys_kill((uint64_t)p);
        for (int t = 0; t < 300 && sys_lookup(part) >= 0; t++)
            sys_sleep(10);
    }
    return 0;
}

static int layout(const char *name)
{
    int64_t d = sys_lookup(name);
    if (d < 0 || free_partitions(name) < 0)
        return 1;
    struct block_request rq = { .op = BLOCK_CLAIM };
    struct block_reply rp;
    if (sys_call((uint64_t)d, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        say("leptinstall: %s is in use (claimed by another program)\n", name);
        return 1;
    }
    int r = layout_claimed(name);
    rq.op = BLOCK_RELEASE;
    sys_call((uint64_t)d, &rq, sizeof rq, &rp, sizeof rp);
    return r;
}

static int layout_claimed(const char *name)
{
    int64_t d = sys_lookup(name);
    int64_t s = sys_lookup("drive");
    uint64_t sectors, drive_sectors;
    if (d < 0 || s < 0 || dev_info((uint64_t)d, &sectors) < 0 ||
        dev_info((uint64_t)s, &drive_sectors) < 0) {
        say("leptinstall: no such disk, or no RAM drive\n");
        return 1;
    }
    dst = (uint64_t)d;
    src_dev = (uint64_t)s;

    static struct ratfs_dev d_src, d_p1;
    d_src = (struct ratfs_dev){ NULL, drive_sectors, drive_read, no_write };
    if (ratfs_open(&drive, &d_src) < 0) {
        say("leptinstall: the RAM drive is not RatFS\n");
        return 1;
    }
    uint64_t need = (uint64_t)(drive.sb.block_count - drive.sb.free_blocks) *
                    (drive.bs / BLOCK_SIZE) + P1_SPARE + chosen_bytes() / BLOCK_SIZE;
    int64_t reg = drive_registry();
    if (reg <= 0) {
        say("leptinstall: the RAM drive has no /var/lib/pkg/registry\n");
        return 1;
    }
    struct inst_layout l;
    if (inst_plan_gpt(sectors, need, 0, 0, &l) < 0 || l.flat || !l.boot) {
        say("leptinstall: %s is too small: it needs %lu MiB at least\n", name,
                   (unsigned long)((INST_V3_ROOT_LBA + need) / INST_MIB + 2));
        return 1;
    }

    /* First the old table goes, with whatever marks the disk had before
       partition 5 (1 MiB) and at its end (a GPT's backup): until the new
       table is written, the disk reads as blank. */
    memset(mbr, 0, sizeof mbr);
    static const uint8_t none[CHUNK * BLOCK_SIZE];
    int bad = 0;
    for (uint64_t at = 0; at < BLK_START && !bad; at += CHUNK)
        bad = dev_write(dst, at, CHUNK, none) < 0;
    for (uint64_t at = sectors - BLK_END; at < sectors && !bad; at += CHUNK)
        bad = dev_write(dst, at, CHUNK, none) < 0;
    if (bad) {
        say("leptinstall: cannot write to the disk\n");
        return 1;
    }
    say("leptinstall: GPT: root %lu MiB, boot %lu MiB, EFI %lu MiB, data %lu MiB\n",
               (unsigned long)(l.p1 / INST_MIB), (unsigned long)(l.boot / INST_MIB),
               (unsigned long)(l.esp / INST_MIB), (unsigned long)(l.p2 / INST_MIB));

    say("leptinstall: copying the system into partition 1 ...\n");
    p1_lba = l.p1_lba;
    d_p1 = (struct ratfs_dev){ NULL, l.p1, p1_read, p1_write };
    struct ratfs_fmt_opts o = {
        .block_size = drive.bs,
        .journal_blocks = drive.sb.journal_blocks ? RATFS_JOURNAL_BLOCKS : 0,
        .blocks = (l.p1 - 1) / (drive.bs / BLOCK_SIZE),
        .mtime = wall_time(),
    };
    uint32_t skip[3] = { (uint32_t)reg, drive_etc("machine-id"),
                         new_name ? drive_etc("hostname") : 0 };
    int r = ratfs_fmt_begin(&root, &d_p1, &o);
    if (r >= 0)
        r = ratfs_fmt_copy_tree_skip(&root, &drive, copy_buf, sizeof copy_buf, skip, 3);
    if (r >= 0)
        r = add_packs((uint32_t)reg);
    if (r >= 0)
        r = add_machine_id();
    if (r >= 0 && new_name)
        r = add_etc("hostname", 0644, name_line, strlen(name_line));
    if (r >= 0)
        r = add_etc("firstrun", 0644, first_text, sizeof first_text - 1);
    if (r >= 0)
        r = ratfs_fmt_finish(&root);
    if (r < 0) {
        say("leptinstall: making the root failed (%d)\n", r);
        return 1;
    }
    static uint8_t sb[BLOCK_SIZE];        /* the backup superblock, in the last sector */
    if (dev_read(dst, l.p1_lba, 1, sb) < 0 || dev_write(dst, l.p1_lba + l.p1 - 1, 1, sb) < 0) {
        say("leptinstall: cannot write the backup superblock\n");
        return 1;
    }
    say("leptinstall: its first start asks for your name and a password\n");
    say("leptinstall: partition 1: %u files and %u directories\n", root.files, root.dirs);

    if (format_ext2(dst, l.boot_lba, l.boot, INST_BOOT_LABEL, 0) < 0)
        return 1;
    if (l.p2 && format_ext2(dst, l.p2_lba, l.p2, "data", 5) < 0)
        l.p2 = 0;

    uint32_t signature = 0;
    while (!signature)
        sys_getrandom(&signature, sizeof signature);
    uint8_t random[96];                 /* the GUIDs */
    sys_getrandom(random, sizeof random);
    memset(mbr, 0, sizeof mbr);
    if (inst_gpt_table(&l, sectors, signature, random, gpt_write, NULL, mbr) < 0 ||
        dev_write(dst, 0, 1, mbr) < 0) {
        say("leptinstall: cannot write the partition table\n");
        return 1;
    }
    say("leptinstall: the disk is laid out\n");
    return 0;
}

/* ------------------------------------------------------------------------ */
/* The boot partition and GRUB                                              */
/* ------------------------------------------------------------------------ */

static char boot_at[MOUNT_POINT_MAX];       /* where our ext2fs is mounted */

static int boot_mounted(void)
{
    static struct mount_entry m[MOUNT_MAX];
    int64_t n = fs_mount_list(m, MOUNT_MAX);
    for (int64_t i = 0; i < n; i++)
        if (strcmp(m[i].server, BOOT_FS) == 0) {
            memcpy(boot_at, m[i].at, sizeof boot_at);
            boot_at[sizeof boot_at - 1] = '\0';
            return 1;
        }
    return 0;
}

static void boot_path(char *out, uint64_t n, const char *rest)
{
    rat_snprintf(out, n, "%s%s", boot_at, rest);
}

#define MAX_MODULES 96              /* as the kernel holds them */
static char names[MAX_MODULES][32];
static int nmod;
static char version[32];                    /* VERSION_ID: /boot/<version> */

/* VERSION_ID in an os-release text, into out (left alone if there is none). */
static void version_in(const char *text, char out[32])
{
    static const char key[] = "VERSION_ID=";
    for (const char *line = text; *line; ) {
        const char *end = line;
        while (*end && *end != '\n')
            end++;
        if (memcmp(line, key, (uint64_t)(end - line) < sizeof key - 1 ? (uint64_t)(end - line) + 1 : sizeof key - 1) == 0) {
            const char *v = line + sizeof key - 1;
            if (*v == '"')
                v++;
            uint64_t k = 0;
            while (v + k < end && v[k] != '"' && v[k] != '/' && v[k] != ' ' && k < 31)
                k++;
            if (k) {
                memcpy(out, v, k);
                out[k] = '\0';
            }
            return;
        }
        line = *end ? end + 1 : end;
    }
}

/* The running system's VERSION_ID (/etc/os-release), or "current". */
static void read_version(void)
{
    static char text[2048];
    struct fs_stat st;
    rat_snprintf(version, sizeof version, "current");
    int64_t h = fs_open("/etc/os-release", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return;
    int64_t n = fs_read((uint32_t)h, 0, text, sizeof text - 1);
    fs_close((uint32_t)h);
    if (n <= 0)
        return;
    text[n] = '\0';
    version_in(text, version);
}

/* Is the root on dev (layout l) the version that runs? 1, or 0 with its
   version in found; -1 if it cannot be read: such a disk would not start
   with new boot files either. */
static int same_version(uint64_t dev, const struct inst_layout *l, char found[32])
{
    static struct ratfs_vol v;
    struct ratfs_dev d = { NULL, l->p1, p1_read, no_write };
    struct ratfs_inode ino;
    static char text[2048];
    dst = dev;
    p1_lba = l->p1_lba;
    if (ratfs_open(&v, &d) < 0)
        return -1;
    int64_t n = ratfs_lookup(&v, RATFS_ROOT, "etc");
    if (n > 0)
        n = ratfs_lookup(&v, (uint32_t)n, "os-release");
    if (n <= 0 || ratfs_inode_get(&v, (uint32_t)n, &ino) < 0 ||
        (n = ratfs_file_read(&v, &ino, 0, text, sizeof text - 1)) <= 0)
        return -1;
    text[n] = '\0';
    read_version();
    version_in(text, found);
    return v.sb.version >= RATFS_VERSION && strcmp(found, version) == 0;
}

/* Copy every boot module into <boot>/boot/<version>/<name>, but the RAM
   drive and the packs: the root has their files. */
static int copy_modules(void)
{
    char path[MOUNT_POINT_MAX + 48];
    nmod = 0;
    for (uint64_t i = 0; ; i++) {
        struct rat_boot_module m = { .index = i };
        int64_t r = sys_boot_module(&m);
        if (r == RAT_ENOENT)
            break;
        int bad = !m.name[0];
        for (int k = 0; m.name[k]; k++)
            bad |= m.name[k] == '/';
        if (r < 0 || bad) {
            say("leptinstall: cannot read boot module %lu\n", (unsigned long)i);
            return -1;
        }
        if (strcmp(m.name, "drive") == 0 || is_pack_module(m.name))
            continue;
        if (nmod == MAX_MODULES) {
            say("leptinstall: too many boot modules\n");
            return -1;
        }
        memcpy(names[nmod++], m.name, 32);
        if (m.size >= 1024 * 1024)
            say("leptinstall: copying %s (%lu MiB)\n", m.name,
                       (unsigned long)(m.size >> 20));
        boot_path(path, sizeof path, "/boot/");
        uint64_t at = strlen(path);
        rat_snprintf(path + at, sizeof path - at, "%s/%s", version, m.name);
        int64_t h = fs_open(path, FS_CREATE | FS_EXCL | FS_WRITE_ACCESS, 0644, NULL);
        if (h < 0) {
            say("leptinstall: cannot create %s (%ld)\n", path, (long)h);
            return -1;
        }
        uint64_t off = 0;
        while (off < m.size) {
            struct rat_boot_module q = { .index = i, .offset = off, .buffer = (uint64_t)data,
                                         .length = sizeof data };
            int64_t n = sys_boot_module(&q);
            if (n <= 0)
                break;
            for (int64_t w = 0; w < n; ) {
                uint64_t k = (uint64_t)(n - w) < FS_DATA_MAX ? (uint64_t)(n - w) : FS_DATA_MAX;
                if (fs_write((uint32_t)h, off + (uint64_t)w, data + w, k) != (int64_t)k) {
                    fs_close((uint32_t)h);
                    say("leptinstall: writing %s failed\n", path);
                    return -1;
                }
                w += (int64_t)k;
            }
            off += (uint64_t)n;
        }
        fs_close((uint32_t)h);
        if (off != m.size) {
            say("leptinstall: reading boot module %s failed\n", m.name);
            return -1;
        }
    }
    return nmod ? 0 : -1;
}

/* A whole file on the boot partition. */
static int put_text(const char *path, const char *text, int64_t len)
{
    int64_t h = len < 0 ? -1 : fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0)
        return -1;
    for (int64_t w = 0; w < len; ) {
        uint64_t k = (uint64_t)(len - w) < FS_DATA_MAX ? (uint64_t)(len - w) : FS_DATA_MAX;
        if (fs_write((uint32_t)h, (uint64_t)w, text + w, k) != (int64_t)k) {
            fs_close((uint32_t)h);
            return -1;
        }
        w += (int64_t)k;
    }
    fs_close((uint32_t)h);
    return 0;
}

/* /boot/<version>/modules (the names in order: the directory is complete),
   then grub.cfg with its one entry (docs/patching.md: patches add one). */
static int write_cfg(uint32_t signature)
{
    static char text[8192];
    char path[MOUNT_POINT_MAX + 64], dir[48], title[48];
    int64_t len = 0;
    for (int i = 0; i < nmod; i++)
        len += rat_snprintf(text + len, sizeof text - (uint64_t)len, "%s\n", names[i]);
    rat_snprintf(dir, sizeof dir, "/boot/%s", version);
    boot_path(path, sizeof path, dir);
    uint64_t at = strlen(path);
    rat_snprintf(path + at, sizeof path - at, "/modules");
    if (put_text(path, text, len) < 0) {
        say("leptinstall: cannot write %s\n", path);
        return -1;
    }
    rat_snprintf(title, sizeof title, "LeptOS %s", version);
    struct inst_boot_entry e = { title, dir, (const char (*)[32])names, nmod };
    len = inst_grub_cfg_versions(text, sizeof text, &e, 1, signature);
    boot_path(path, sizeof path, "/boot/grub/grub.cfg");
    if (put_text(path, text, len) < 0) {
        say("leptinstall: cannot write grub.cfg\n");
        return -1;
    }
    return 0;
}

/* Format the boot partition and put the running system's files on it. */
static int fill_boot(const char *name, uint32_t signature)
{
    if (sys_lookup(BOOT_DEV) >= 0) {
        say("leptinstall: another installer is running\n");
        return -1;
    }
    const char *dpa[4] = { "diskpart", name, "3", BOOT_DEV };
    int64_t dp = run("/sbin/diskpart", dpa, 4, 0);
    int64_t bdev = dp < 0 ? -1 : find(BOOT_DEV, 300);
    if (bdev < 0) {
        say("leptinstall: cannot serve the boot partition\n");
        stop(dp);
        return -1;
    }
    uint64_t bsect;
    if (dev_info((uint64_t)bdev, &bsect) < 0 ||
        format_ext2((uint64_t)bdev, 0, bsect, INST_BOOT_LABEL, 0) < 0) {
        stop(dp);
        return -1;
    }

    static const char *const fs_argv[] = { "ext2fs", BOOT_DEV, BOOT_FS };
    int64_t fs = run("/sbin/ext2fs", fs_argv, 3, 0);
    int up = 0;
    for (int i = 0; fs > 0 && i < 300 && !(up = boot_mounted()); i++)
        sys_sleep(10);
    if (!up) {
        say("leptinstall: the boot partition does not mount\n");
        stop(fs);
        stop(dp);
        return -1;
    }

    char path[MOUNT_POINT_MAX + 32];
    boot_path(path, sizeof path, "/boot");
    int rc = fs_mkdir(path, 0755) < 0 ? -1 : 0;
    boot_path(path, sizeof path, "/boot/grub");
    if (rc == 0 && fs_mkdir(path, 0755) < 0)
        rc = -1;
    read_version();
    char sub[48];
    rat_snprintf(sub, sizeof sub, "/boot/%s", version);
    boot_path(path, sizeof path, sub);
    if (rc == 0 && fs_mkdir(path, 0755) < 0)
        rc = -1;
    if (rc == 0)
        rc = copy_modules();
    if (rc == 0)
        rc = write_cfg(signature);
    if (rc == 0)
        say("leptinstall: the boot partition has %d files and grub.cfg\n", nmod);

    /* ext2fs marks its volume clean after 2 s without requests. */
    sys_sleep(2600);
    fs_umount(boot_at);
    stop(fs);
    stop(dp);
    return rc;
}

static uint8_t *read_file(const char *path, uint64_t *len, uint64_t pad)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return NULL;
    uint64_t room = (st.size + pad + 4095) & ~4095ull;
    int64_t mem = sys_mmap(0, room);
    if (mem < 0) {
        fs_close((uint32_t)h);
        return NULL;
    }
    uint8_t *b = (uint8_t *)mem;
    memset(b, 0, room);
    uint64_t got = 0;
    while (got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, b + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    *len = got;
    return got == st.size ? b : NULL;
}

/* The EFI System Partition, written whole: FAT32 holding GRUB for UEFI. */
static uint64_t esp_dev, esp_lba;

static int esp_write(void *ctx, uint64_t sector, uint32_t n, const void *b)
{
    (void)ctx;
    return dev_write_all(esp_dev, esp_lba + sector, n, b);
}

static int write_esp(uint64_t dev, const struct inst_layout *l)
{
    uint64_t len;
    uint8_t *efi = read_file(GRUB_EFI, &len, 0);
    if (!efi) {
        say("leptinstall: GRUB for UEFI is missing (" GRUB_EFI ")\n");
        return -1;
    }
    uint32_t id = 0;
    sys_getrandom(&id, sizeof id);
    struct fat32_file f = { ESP_FILE, efi, len };
    esp_dev = dev;
    esp_lba = l->esp_lba;
    int r = fat32_format(esp_write, NULL, l->esp, (uint32_t)l->esp_lba, INST_ESP_LABEL, id, &f, 1);
    sys_munmap((uint64_t)efi, (len + 4095) & ~4095ull);
    if (r < 0) {
        say("leptinstall: writing the EFI System Partition failed (%d)\n", r);
        return -1;
    }
    say("leptinstall: the EFI System Partition has " ESP_FILE " (%lu KiB)\n",
        (unsigned long)(len / 1024));
    return 0;
}

/* GRUB: core.img in the sectors before partition 1 (MBR) or in the BIOS
   boot partition (GPT), then boot.img's code into the MBR (last). */
static int write_grub(uint64_t dev, const struct inst_layout *l)
{
    uint64_t at = l->gpt ? l->bios_lba : 1;
    uint64_t room = l->gpt ? l->bios : l->p1_lba - 1;
    uint64_t blen, clen;
    uint8_t *bimg = read_file(GRUB_DIR "/boot.img", &blen, 0);
    uint8_t *core = read_file(GRUB_DIR "/core.img", &clen, BLOCK_SIZE);
    if (!bimg || !core || blen != BLOCK_SIZE) {
        say("leptinstall: GRUB's images are missing (" GRUB_DIR ")\n");
        return -1;
    }
    uint64_t csec = inst_core_sectors(clen);
    if (!room || inst_grub_core(core, clen, at, room) < 0) {
        say("leptinstall: core.img is not GRUB's, or does not fit where it goes\n");
        return -1;
    }
    if (dev_write_all(dev, at, csec, core) < 0 || dev_read(dev, 0, 1, mbr) < 0 ||
        inst_grub_mbr(mbr, bimg, at) < 0 || dev_write(dev, 0, 1, mbr) < 0) {
        say("leptinstall: writing GRUB failed\n");
        return -1;
    }
    say("leptinstall: GRUB: the MBR and sectors %lu-%lu\n", (unsigned long)at,
        (unsigned long)(at + csec - 1));
    return 0;
}

/* ------------------------------------------------------------------------ */

static uint64_t parse_u64(const char *s, int *ok)
{
    uint64_t v = 0;
    *ok = *s != '\0';
    for (; *s; s++) {
        if (*s < '0' || *s > '9') {
            *ok = 0;
            return 0;
        }
        v = v * 10 + (uint64_t)(*s - '0');
    }
    return v;
}

static int upgraded;                    /* --upgraded: sysupgrade renewed the root */

static int cmd_install(const char *name, int update, int erase, uint64_t erase_mib,
                       const char *spec)
{
    int known = 0;
    for (unsigned i = 0; i < sizeof disks / sizeof disks[0]; i++)
        known |= strcmp(name, disks[i]) == 0;
    int64_t d = known ? sys_lookup(name) : -1;
    uint64_t sectors;
    if (d < 0 || dev_info((uint64_t)d, &sectors) < 0) {
        say("leptinstall: no disk '%s' (leptinstall list shows them)\n", name);
        return 1;
    }
    uint64_t mib = sectors / INST_MIB;
    struct inst_layout l;
    enum state s = disk_state((uint64_t)d, &l);

    /* Kept: versions 3 and 2, unless --erase asks for a new layout. */
    int keep = !erase && (s == LEPTOS || s == LEPTOS_V2);

    /* The packs: live (the disk's root is the running one) or into the new
       root (erased); else the disk's root is not here to change. */
    load_packs();
    if (!update && choose_packs(spec) < 0)
        return 2;
    if (spec && !npacks)
        say("leptinstall: no packs come with this system: --packs ignored\n");
    int live = keep && root_runs_from((uint64_t)d);
    char found[32] = "an unknown version";
    int same = keep && !live && !upgraded ? same_version((uint64_t)d, &l, found) : 1;
    if (same < 0) {
        say("leptinstall: the LeptOS on %s cannot be read, so it would not start. Its root needs "
            "a check (fsck.ratfs -y), or erase the disk:\n  leptinstall install %s --erase %lu\n",
            name, name, (unsigned long)mib);
        return 1;
    }
    if (!same) {
        say("leptinstall: %s has another LeptOS (%s; this is %s). Its programs and the boot files "
            "must fit together: upgrade it with the disc's \"System Patcher\" entry instead.\n",
            name, found, version);
        return 1;
    }
    if (!update && npacks && (live || !keep) && verify_chosen() < 0)
        return 1;
    if (!keep) {
        if (update) {
            say("leptinstall: LeptOS is not installed on %s (%s); use install\n", name,
                state_text(s));
            return 1;
        }
        if (s != BLANK && (!erase || erase_mib != mib)) {
            say("leptinstall: %s (%lu MiB) holds %s.\n", name, (unsigned long)mib,
                state_text(s));
            say("Installing erases all of it. To go on, give its size:\n"
                "  leptinstall install %s --erase %lu\n", name, (unsigned long)mib);
            return 2;
        }
        if (system_disk((uint64_t)d)) {
            say("leptinstall: the running system uses %s, so it cannot be erased.\n"
                       "Restart from the ISO or USB stick with \"LeptOS from RAM, disks "
                       "untouched\" and install from there.\n", name);
            return 1;
        }
        say("leptinstall: erasing %s and laying it out\n", name);
        if (layout(name) != 0) {
            say("leptinstall: laying out %s failed\n", name);
            return 1;
        }
        if (disk_state((uint64_t)d, &l) != LEPTOS) {   /* (and the signature, again) */
            say("leptinstall: the new layout does not read back\n");
            return 1;
        }
    }

    uint32_t signature = disk_signature;
    say("leptinstall: %s %s (%s): the boot partition (signature %08x)\n",
               update ? "updating" : "installing on", name,
               l.gpt ? "GPT" : "MBR", signature);
    if (!signature) {
        say("leptinstall: the disk has no signature\n");
        return 1;
    }
    if (live && packs_live(update) < 0) {
        say("leptinstall: FAILED; the boot partition was not changed\n");
        return 1;
    }
    if (new_name && live && name_live() < 0)
        return 1;
    if (!update && live && first_live() < 0)
        return 1;
    if (new_name && keep && !live)
        say("leptinstall: %s keeps its root, and with it its name: --name ignored\n", name);
    if (keep && !live && npacks)
        say("leptinstall: the running system's root is not on %s, so its packs stay as they "
            "are; if it has any from the ISO (/proc/boot), start the ISO's \"LeptOS\" entry "
            "with %s attached and run leptinstall update %s\n", name, name, name);
    if (fill_boot(name, signature) < 0 || (l.gpt && write_esp((uint64_t)d, &l) < 0) ||
        write_grub((uint64_t)d, &l) < 0) {
        say("leptinstall: FAILED; the disk does not boot (its root and data are kept)\n");
        return 1;
    }
    if (l.gpt)
        say("leptinstall: done. %s starts LeptOS with UEFI (Secure Boot off) or a BIOS: "
            "remove the ISO or USB stick and restart.\n", name);
    else
        say("leptinstall: done. %s starts LeptOS with a BIOS only (an MBR disk; install --erase "
            "<MiB> lays it out anew for UEFI): remove the ISO or USB stick and restart.\n", name);
    return 0;
}

static int usage(void)
{
    say("usage: leptinstall list [--packs] [--lang <ll[_CC]>]\n"
          "       leptinstall packs [--lang <ll[_CC]>]\n"
          "       leptinstall install <disk> [--erase <MiB>] [--packs <a,b,...>|all|none] [--name <name>]\n"
          "       leptinstall update <disk>\n");
    return 2;
}

int main(uint64_t argc, uint64_t arg1)
{
    char **argv = (char **)arg1;
    if (!argv || argc < 2)
        return usage();
    find_pty(argv + argc + 1);
    uint32_t uid, gid;
    sys_getcred(&uid, &gid);
    if (uid != 0) {
        say("leptinstall: only root may install (sudo leptinstall ...)\n");
        return 1;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "list") == 0 || strcmp(cmd, "packs") == 0) {
        int with_packs = cmd[0] == 'p';
        for (uint64_t i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--packs") == 0 && cmd[0] == 'l')
                with_packs = 1;
            else if (strcmp(argv[i], "--lang") == 0 && i + 1 < argc)
                title_lang = argv[++i];
            else
                return usage();
        }
        if (cmd[0] == 'p')
            return cmd_packs();
        cmd_list();
        if (with_packs) {
            say("packs\n");
            cmd_packs();
        }
        return 0;
    }
    if (strcmp(cmd, "update") == 0 && argc == 4 && strcmp(argv[3], "--upgraded") == 0)
        upgraded = 1;
    if (strcmp(cmd, "update") == 0 && argc == 3 + (uint64_t)upgraded)
        return cmd_install(argv[2], 1, 0, 0, NULL);
    if (strcmp(cmd, "install") == 0 && argc >= 3) {
        int erase = 0;
        uint64_t mib = 0;
        const char *spec = NULL;
        for (uint64_t i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--erase") == 0 && i + 1 < argc) {
                int ok;
                mib = parse_u64(argv[++i], &ok);
                if (!ok)
                    return usage();
                erase = 1;
            } else if (strcmp(argv[i], "--packs") == 0 && i + 1 < argc) {
                spec = argv[++i];
            } else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
                new_name = argv[++i];
                if (!hostname_ok(new_name)) {
                    say("leptinstall: %s: not a name: 1 to 63 letters, digits and hyphens "
                        "(no hyphen at either end)\n", new_name);
                    return 2;
                }
                rat_snprintf(name_line, sizeof name_line, "%s\n", new_name);
            } else {
                return usage();
            }
        }
        return cmd_install(argv[2], 0, erase, mib, spec);
    }
    return usage();
}
