/*
 * boottest - checks of what the installer will copy: the boot modules as
 * the kernel holds them (/proc/boot, through sys_boot_module), and the
 * names the disk driver serves.
 *
 *   - /proc/boot lists cmdline, then the modules in grub.cfg's order,
 *     starting with the kernel's own file ("kernel"), then "drive";
 *   - /proc/boot/kernel reads back whole, its size as stat says, and is an
 *     x86-64 ELF; /proc/boot/drive starts with a RatFS superblock;
 *   - /proc/boot/cmdline reads as text;
 *   - the pre-installed packs are modules too (<name>.lapp, mk/iso.mk):
 *     each starts as a zip does, and tests.lapp, this program's own pack,
 *     is among them, read at an offset as packfs reads it;
 *   - a user other than root may read the cmdline but not a module;
 *   - every disk has its own driver, sata0, sata1, ... and nvme0, ...
 *     without gaps; "disk", if served, is one of them: with root= on the
 *     command line, any; without, the first (sata0, else nvme0).
 */

#include "rat.h"
#include "fs.h"
#include <rat/ratfs.h>

static int failures;

static void check(int ok, const char *what)
{
    rat_printf("boottest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static uint8_t buf[FS_DATA_MAX];

/* Read a whole file in pieces; its length, or negative. first[] gets its
   first bytes. */
static int64_t read_all(const char *path, uint8_t *first, uint32_t first_len)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t total = 0;
    for (;;) {
        int64_t n = fs_read((uint32_t)h, total, buf, sizeof buf);
        if (n < 0) {
            fs_close((uint32_t)h);
            return n;
        }
        if (n == 0)
            break;
        if (total < first_len)
            memcpy(first + total, buf,
                   (uint64_t)n < first_len - total ? (uint64_t)n : first_len - total);
        total += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    return total == st.size ? (int64_t)total : -1000;
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    /* The listing: cmdline first, then kernel and drive. */
    char names[4][FS_NAME_MAX];
    int count = 0;
    static char packs[96][FS_NAME_MAX];
    int npacks = 0;
    int64_t dir = fs_open("/proc/boot", FS_READ_ACCESS, 0, NULL);
    check(dir >= 0, "/proc/boot opens");
    uint64_t modules = 0;
    if (dir >= 0) {
        char name[FS_NAME_MAX];
        for (int64_t i = 0; (i = fs_list((uint32_t)dir, (uint64_t)i, name, NULL)) >= 0; i++) {
            if (count < 4)
                memcpy(names[count++], name, FS_NAME_MAX);
            size_t len = strlen(name);
            if (len > 5 && strcmp(name + len - 5, ".lapp") == 0 && npacks < 96)
                memcpy(packs[npacks++], name, FS_NAME_MAX);
            modules++;
        }
        fs_close((uint32_t)dir);
    }
    check(count >= 3 && strcmp(names[0], "cmdline") == 0 && strcmp(names[1], "kernel") == 0 &&
          strcmp(names[2], "drive") == 0, "/proc/boot lists cmdline, kernel, drive first");
    rat_printf("boottest: %lu boot modules\n", modules - 1);

    /* The kernel's file, whole. */
    uint8_t head[64];
    int64_t n = read_all("/proc/boot/kernel", head, sizeof head);
    check(n > 64 && memcmp(head, "\x7f" "ELF", 4) == 0 && head[4] == 2 && head[18] == 62,
          "/proc/boot/kernel reads whole: an x86-64 ELF of the size stat gives");

    /* The RAM drive: a RatFS. */
    struct fs_stat st;
    int64_t h = fs_open("/proc/boot/drive", FS_READ_ACCESS, 0, &st);
    n = h >= 0 ? fs_read((uint32_t)h, 0, buf, 512) : h;
    if (h >= 0)
        fs_close((uint32_t)h);
    check(n == 512 && memcmp(buf, RATFS_MAGIC, 8) == 0 && st.size % 4096 == 0,
          "/proc/boot/drive is the RAM drive's RatFS");

    /* The packs: zips, served at any offset (packfs reads the central
       directory at the end first). */
    int zips = 0, tests = 0;
    for (int i = 0; i < npacks; i++) {
        char path[FS_NAME_MAX + 16];
        rat_snprintf(path, sizeof path, "/proc/boot/%s", packs[i]);
        h = fs_open(path, FS_READ_ACCESS, 0, &st);
        uint8_t z[4];
        n = h >= 0 ? fs_read((uint32_t)h, 0, z, 4) : h;
        int64_t tail = h >= 0 && st.size > 22 ? fs_read((uint32_t)h, st.size - 22, buf, 4) : -1;
        if (h >= 0)
            fs_close((uint32_t)h);
        zips += n == 4 && memcmp(z, "PK\3\4", 4) == 0 && tail == 4 && memcmp(buf, "PK\5\6", 4) == 0;
        tests += strcmp(packs[i], "tests.lapp") == 0;
    }
    rat_printf("boottest: %d pack modules\n", npacks);
    check(npacks > 0 && zips == npacks && tests == 1,
          "the packs are boot modules, zips read whole from either end (tests.lapp among them)");

    /* The command line. */
    n = read_all("/proc/boot/cmdline", head, sizeof head - 1);
    check(n >= 0, "/proc/boot/cmdline reads");

    /* Somebody else: the cmdline, not the modules. */
    int64_t child_ok = 1;
    if (sys_setcred(1000, 100) == 0) {
        check(fs_open("/proc/boot/kernel", FS_READ_ACCESS, 0, NULL) == RAT_EACCES,
              "a user may not read /proc/boot/kernel");
        struct rat_boot_module m = { .index = 0 };
        check(sys_boot_module(&m) == RAT_EPERM, "a user may not call boot_module");
        h = fs_open("/proc/boot/cmdline", FS_READ_ACCESS, 0, NULL);
        check(h >= 0, "a user may read /proc/boot/cmdline");
        if (h >= 0)
            fs_close((uint32_t)h);
    } else {
        child_ok = 0;
    }
    check(child_ok, "becoming user 1000");

    /* The disks' names. */
    int64_t sata = sys_lookup("sata0"), nvme = sys_lookup("nvme0");
    int64_t disk = sys_lookup("disk");
    /* Every disk has its own driver: sata<n> and nvme<n> are numbered
       without gaps, and no two share a process. */
    int64_t pids[12];
    int ndisks = 0, distinct = 1, gapless = 1, disk_is_one = 0;
    for (int kind = 0; kind < 2; kind++) {
        int missing = 0;
        for (int i = 0; i < (kind ? 4 : 8); i++) {
            char name[8];
            rat_snprintf(name, sizeof name, kind ? "nvme%d" : "sata%d", i);
            int64_t p = sys_lookup(name);
            if (p < 0) {
                missing = 1;
                continue;
            }
            gapless &= !missing;
            for (int j = 0; j < ndisks; j++)
                distinct &= pids[j] != p;
            disk_is_one |= p == disk;
            pids[ndisks++] = p;
        }
    }
    if (ndisks > 1) {
        rat_printf("boottest: %d disks\n", ndisks);
        check(distinct, "every disk has its own driver");
        check(gapless, "sata<n> and nvme<n> are numbered without gaps");
    }
    int rooted = 0;
    h = fs_open("/proc/boot/cmdline", FS_READ_ACCESS, 0, NULL);
    if (h >= 0) {
        int64_t n = fs_read((uint32_t)h, 0, buf, sizeof(buf) - 1);
        fs_close((uint32_t)h);
        for (int64_t i = 0; i + 5 <= n && !rooted; i++)
            rooted = (i == 0 || buf[i - 1] == ' ') && buf[i] == 'r' && buf[i + 1] == 'o' &&
                     buf[i + 2] == 'o' && buf[i + 3] == 't' && buf[i + 4] == '=';
    }
    if (sata < 0 && nvme < 0) {
        rat_printf("boottest: no disk: names not checked\n");
    } else if (disk >= 0 && rooted) {
        check(disk_is_one, "'disk' is the driver of one of the disks (root=)");
    } else if (disk >= 0) {
        check(disk == (sata >= 0 ? sata : nvme), "'disk' is the first disk's driver (no root=)");
    }

    rat_printf("boottest: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
