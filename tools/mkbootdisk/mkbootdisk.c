/*
 * mkbootdisk - make a whole LeptOS disk on the build machine: one that
 * boots by itself, with no ISO (make disk). It is what the installer
 * (leptinstall) makes on a real disk, made from the build's files, with
 * the same library (src/user/lib/install) and the same formatters.
 *
 *   mkbootdisk items <grub.cfg> <dir>
 *       the boot partition's files as mkext2 items, one per line:
 *       "boot/<name>=<dir>/<file>" for every module2 line of the ISO's
 *       load_ratkernel (the kernel's own file is one of them)
 *
 *   mkbootdisk cfg <signature> <grub.cfg>
 *       the boot partition's grub.cfg, loading the same modules in the
 *       same order, with root=<signature> (8 hex digits)
 *
 *   mkbootdisk disk <out> <MiB> <signature> <drive.img> <boot-partition.img>
 *                   <boot.img> <core.img> <BOOTX64.EFI>
 *       the disk: layout version 3 (install.h), a GPT disk that boots with
 *       UEFI or a BIOS. Partition 1 a RatFS of its size with the drive
 *       image's files copied in; partition 3 the boot partition image
 *       (mkext2 made it, LEPTBOOT); partition 2 an empty ext2 "data";
 *       partition 4 the EFI System Partition (FAT32) holding
 *       EFI/BOOT/BOOTX64.EFI; partition 5, BIOS boot, holding core.img;
 *       GRUB's boot.img code in the protective MBR.
 *
 *   mkbootdisk disk-mbr <same arguments>
 *       layout version 2 instead: an MBR, core.img after it (BIOS only;
 *       BOOTX64.EFI is not used).
 *
 * The output is sparse; VBoxManage convertfromraw makes a VDI of it.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ratfs_lib.h"
#include "ext2fmt.h"
#include "install.h"
#include "fat32.h"

#define MAX_MODULES 96

static void die(const char *what, const char *detail)
{
    fprintf(stderr, "mkbootdisk: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
    exit(1);
}

/* ---- the ISO's grub.cfg: its modules ---- */

static char files[MAX_MODULES][256];
static char names[MAX_MODULES][32];
static int nmod;

/* The "module2 /boot/<file> <name>" lines inside function load_ratkernel. */
static void read_modules(const char *cfg)
{
    FILE *f = fopen(cfg, "r");
    if (!f)
        die("cannot open", cfg);
    char line[512];
    int inside = 0;
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (strncmp(p, "function load_ratkernel", 23) == 0) {
            inside = 1;
            continue;
        }
        if (!inside)
            continue;
        if (*p == '}')
            break;
        char file[256], name[64];
        if (sscanf(p, "module2 /boot/%255s %63s", file, name) != 2)
            continue;
        if (nmod == MAX_MODULES)
            die("too many modules in", cfg);
        if (strlen(name) >= sizeof names[0])
            die("module name too long", name);
        snprintf(files[nmod], sizeof files[0], "%s", file);
        memcpy(names[nmod], name, strlen(name) + 1);
        nmod++;
    }
    fclose(f);
    if (!nmod)
        die("no module2 lines in load_ratkernel of", cfg);
}

static uint32_t parse_sig(const char *s)
{
    char *end;
    unsigned long v = strtoul(s, &end, 16);
    if (strlen(s) != 8 || *end || !v)
        die("the signature must be 8 hex digits, not 0", s);
    return (uint32_t)v;
}

/* ---- the output disk ---- */

static int out_fd;
static uint64_t part_lba;               /* where the partition being made starts */

static int out_read(void *ctx, uint64_t sector, uint32_t n, void *buf)
{
    (void)ctx;
    return pread(out_fd, buf, (size_t)n * 512, (off_t)((part_lba + sector) * 512)) ==
           (ssize_t)n * 512 ? 0 : -1;
}

static int out_write(void *ctx, uint64_t sector, uint32_t n, const void *buf)
{
    (void)ctx;
    return pwrite(out_fd, buf, (size_t)n * 512, (off_t)((part_lba + sector) * 512)) ==
           (ssize_t)n * 512 ? 0 : -1;
}

/* The whole disk, for the GPT (parttable's callback). */
static int disk_write(void *ctx, uint64_t sector, uint32_t n, void *buf)
{
    (void)ctx;
    return pwrite(out_fd, buf, (size_t)n * 512, (off_t)(sector * 512)) ==
           (ssize_t)n * 512 ? 0 : -1;
}

static int out_write_bytes(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    (void)ctx;
    return pwrite(out_fd, data, len, (off_t)(part_lba * 512 + offset)) == (ssize_t)len ? 0 : -1;
}

static int drive_fd;

static int drive_read(void *ctx, uint64_t sector, uint32_t n, void *buf)
{
    (void)ctx;
    return pread(drive_fd, buf, (size_t)n * 512, (off_t)(sector * 512)) ==
           (ssize_t)n * 512 ? 0 : -1;
}

static int no_write(void *ctx, uint64_t sector, uint32_t n, const void *buf)
{
    (void)ctx; (void)sector; (void)n; (void)buf;
    return -1;
}

static uint8_t *read_file(const char *path, uint64_t *len)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0)
        die("cannot open", path);
    uint8_t *b = calloc(1, (size_t)st.st_size + 512);
    if (!b || read(fd, b, (size_t)st.st_size) != st.st_size)
        die("cannot read", path);
    close(fd);
    *len = (uint64_t)st.st_size;
    return b;
}

static struct ratfs_vol drive;
static struct ratfs_build root;
static uint8_t copy_buf[1 << 16];

static void make_root(const struct inst_layout *l)
{
    part_lba = l->p1_lba;
    static struct ratfs_dev d;
    d = (struct ratfs_dev){ NULL, l->p1, out_read, out_write };
    struct ratfs_fmt_opts o = {
        .block_size = drive.bs,
        .journal_blocks = drive.sb.journal_blocks ? RATFS_JOURNAL_BLOCKS : 0,
        .blocks = (l->p1 - 1) / (drive.bs / 512),       /* the last sector: the backup */
    };
    if (ratfs_fmt_begin(&root, &d, &o) < 0)
        die("cannot format partition 1", NULL);
    int n = ratfs_fmt_copy_tree(&root, &drive, copy_buf, sizeof copy_buf);
    if (n < 0 || ratfs_fmt_finish(&root) < 0)
        die("cannot copy the drive into partition 1", NULL);
    uint8_t sb[512];
    if (out_read(NULL, 0, 1, sb) < 0 || out_write(NULL, l->p1 - 1, 1, sb) < 0)
        die("cannot write the backup superblock", NULL);
    printf("mkbootdisk: partition 1: RatFS, %u blocks of %u bytes, %d files copied\n",
           root.v.sb.block_count, root.v.sb.block_size, n);
}

static void make_data(const struct inst_layout *l)
{
    part_lba = l->p2_lba;
    struct ext2fmt_dev d = { NULL, l->p2 * 512, out_write_bytes };
    struct ext2fmt_opts o = { .reserved_percent = 5, .label = "data",
                              .now = (uint32_t)time(NULL) };
    if (getrandom(o.uuid, sizeof o.uuid, 0) != sizeof o.uuid ||
        getrandom(o.hash_seed, sizeof o.hash_seed, 0) != sizeof o.hash_seed)
        die("no random bytes", NULL);
    o.uuid[6] = (uint8_t)((o.uuid[6] & 0x0F) | 0x40);
    o.uuid[8] = (uint8_t)((o.uuid[8] & 0x3F) | 0x80);
    struct ext2fmt_result r;
    if (ext2fmt_format(&d, &o, &r) < 0)
        die("cannot format partition 2", NULL);
    printf("mkbootdisk: partition 2: ext2 'data', %u blocks of %u bytes\n", r.blocks,
           r.block_size);
}

static void put_boot(const struct inst_layout *l, const char *image)
{
    uint64_t len;
    uint8_t *b = read_file(image, &len);
    if (len > l->boot * 512)
        die("the boot partition image is bigger than the boot partition", image);
    if (pwrite(out_fd, b, len, (off_t)(l->boot_lba * 512)) != (ssize_t)len)
        die("cannot write the boot partition", NULL);
    free(b);
    printf("mkbootdisk: partition 3: the boot partition, %lu KiB\n", (unsigned long)(len / 1024));
}

/* Partition 4: the EFI System Partition, FAT32, with GRUB for UEFI. */
static void make_esp(const struct inst_layout *l, const char *efi_img)
{
    uint64_t len;
    uint8_t *efi = read_file(efi_img, &len);
    uint32_t id;
    if (getrandom(&id, sizeof id, 0) != sizeof id)
        die("no random bytes", NULL);
    struct fat32_file f = { "EFI/BOOT/BOOTX64.EFI", efi, len };
    part_lba = l->esp_lba;
    int r = fat32_format(out_write, NULL, l->esp, (uint32_t)l->esp_lba, INST_ESP_LABEL, id, &f, 1);
    if (r < 0) {
        char why[16];
        snprintf(why, sizeof why, "%d", r);
        die("cannot format the EFI System Partition", why);
    }
    free(efi);
    printf("mkbootdisk: partition 4: EFI System Partition, FAT32, EFI/BOOT/BOOTX64.EFI "
           "(%lu KiB)\n", (unsigned long)(len / 1024));
}

static int make_disk(char **a, int gpt)
{
    const char *out = a[0], *drive_img = a[3], *boot_part = a[4], *boot_img = a[5],
               *core_img = a[6], *efi_img = a[7];
    uint64_t mib = strtoull(a[1], NULL, 10);
    uint32_t sig = parse_sig(a[2]);
    uint64_t sectors = mib * INST_MIB;

    drive_fd = open(drive_img, O_RDONLY);
    struct stat st;
    if (drive_fd < 0 || fstat(drive_fd, &st) < 0)
        die("cannot open", drive_img);
    static struct ratfs_dev dd;
    dd = (struct ratfs_dev){ NULL, (uint64_t)st.st_size / 512, drive_read, no_write };
    if (ratfs_open(&drive, &dd) < 0)
        die("not RatFS", drive_img);
    uint64_t need = (uint64_t)(drive.sb.block_count - drive.sb.free_blocks) * (drive.bs / 512) +
                    16 * INST_MIB;

    struct inst_layout l;
    if ((gpt ? inst_plan_gpt(sectors, need, 0, 0, &l) : inst_plan(sectors, need, 0, 0, &l)) < 0 ||
        l.flat || !l.boot)
        die("the disk is too small for a boot partition", a[1]);

    out_fd = open(out, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0 || ftruncate(out_fd, (off_t)(sectors * 512)) < 0)
        die("cannot make", out);
    printf("mkbootdisk: %s: %lu MiB, %s; root %lu MiB, boot %lu MiB, data %lu MiB; "
           "signature %08x\n", out, (unsigned long)mib, gpt ? "GPT (layout 3)" : "MBR (layout 2)",
           (unsigned long)(l.p1 / INST_MIB), (unsigned long)(l.boot / INST_MIB),
           (unsigned long)(l.p2 / INST_MIB), sig);

    make_root(&l);
    if (l.p2)
        make_data(&l);
    put_boot(&l, boot_part);
    if (gpt)
        make_esp(&l, efi_img);

    /* GRUB: core.img into the gap (MBR) or the BIOS boot partition (GPT). */
    uint64_t blen, clen;
    uint8_t *bimg = read_file(boot_img, &blen);
    uint8_t *core = read_file(core_img, &clen);
    uint64_t at = gpt ? l.bios_lba : 1, room = gpt ? l.bios : l.p1_lba - 1;
    if (blen != 512 || inst_grub_core(core, clen, at, room) < 0)
        die("boot.img or core.img is not GRUB's, or core.img is too big", NULL);
    uint64_t csec = inst_core_sectors(clen);
    if (pwrite(out_fd, core, csec * 512, (off_t)(at * 512)) != (ssize_t)(csec * 512))
        die("cannot write core.img", NULL);

    /* The table, then sector 0 (last). */
    uint8_t mbr[512] = { 0 };
    if (inst_grub_mbr(mbr, bimg, at) < 0)
        die("boot.img is not a boot sector", boot_img);
    if (gpt) {
        uint8_t random[96];
        if (getrandom(random, sizeof random, 0) != sizeof random)
            die("no random bytes", NULL);
        if (inst_gpt_table(&l, sectors, sig, random, disk_write, NULL, mbr) < 0)
            die("cannot write the GPT", NULL);
    } else {
        inst_mbr_table(&l, sig, mbr);
    }
    if (pwrite(out_fd, mbr, 512, 0) != 512 || close(out_fd) < 0)
        die("cannot write the MBR", NULL);
    printf("mkbootdisk: GRUB: boot code in the MBR, core.img in sectors %lu-%lu\n",
           (unsigned long)at, (unsigned long)(at + csec - 1));
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: mkbootdisk items <grub.cfg> <dir>\n"
                    "       mkbootdisk cfg <signature> <grub.cfg>\n"
                    "       mkbootdisk disk|disk-mbr <out> <MiB> <signature> <drive.img> "
                    "<boot-partition.img> <boot.img> <core.img> <BOOTX64.EFI>\n");
    exit(2);
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "items") == 0) {
        read_modules(argv[2]);
        for (int i = 0; i < nmod; i++)
            printf("boot/%s=%s/%s\n", names[i], argv[3], files[i]);
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "cfg") == 0) {
        uint32_t sig = parse_sig(argv[2]);
        read_modules(argv[3]);
        static char text[16384];
        if (inst_grub_cfg(text, sizeof text, (const char (*)[32])names, nmod, sig) < 0)
            die("grub.cfg too long", NULL);
        fputs(text, stdout);
        return 0;
    }
    if (argc == 10 && strcmp(argv[1], "disk") == 0)
        return make_disk(argv + 2, 1);
    if (argc == 10 && strcmp(argv[1], "disk-mbr") == 0)
        return make_disk(argv + 2, 0);
    usage();
    return 2;
}
