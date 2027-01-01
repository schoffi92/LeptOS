/*
 * install.c - the disk layout LeptOS boots from, and GRUB on it
 * (install.h).
 */

#include "install.h"

/* The safe-mode boot entry (src/boot/grub.cfg says what each word does). */
#define SAFE_ARGS    "nomsi timer=pit clock=pmtimer nogpu ncpus=1"
#define SAFE_COMMENT "For when LeptOS misbehaves on this PC (docs/install.md)."

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#define P1_DEFAULT_MIN (1024 * INST_MIB)    /* the default: 10%, but at least 1 GiB */
#define MBR_MAX        0xFFFFFFFFull        /* an MBR's 32-bit sector fields: 2 TiB */

/* GRUB's boot.img (grub-core/boot/i386/pc/boot.S; include/grub/i386/pc/boot.h). */
#define BOOT_BPB_START     0x03             /* a BIOS parameter block may live here */
#define BOOT_BPB_END       0x5A
#define BOOT_KERNEL_SECTOR 0x5C             /* u64: where core.img starts */
#define BOOT_BOOT_DRIVE    0x64             /* u8: 0xFF = the drive the BIOS booted */
#define BOOT_DRIVE_CHECK   0x66             /* a jump grub-bios-setup turns into nops
                                               on a hard disk */
#define BOOT_CODE_END      440              /* the signature and the table follow */

/* GRUB's diskboot.img, core.img's first sector (diskboot.S): its last 12
   bytes are the blocklist of the sectors after it, {u64 start, u16 count,
   u16 segment}; the 12 bytes before them are the end-of-list entry (0). */
#define CORE_LIST      (512 - 12)
#define CORE_SEGMENT   0x820                /* where the rest is loaded */

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int inst_plan(uint64_t disk, uint64_t need, uint64_t root_mib, uint64_t root_pct,
              struct inst_layout *l)
{
    memset(l, 0, sizeof *l);
    uint64_t room = disk > INST_P1_LBA ? disk - INST_P1_LBA : 0;
    uint64_t p1 = root_mib ? root_mib * INST_MIB
                : root_pct ? disk / 100 * root_pct
                : disk / 10 > P1_DEFAULT_MIN ? disk / 10 : P1_DEFAULT_MIN;
    if (p1 < need)
        p1 = need;
    p1 = (p1 + INST_MIB - 1) / INST_MIB * INST_MIB;     /* whole MiB */
    if (p1 > MBR_MAX)
        p1 = MBR_MAX / INST_MIB * INST_MIB;

    uint64_t boot = INST_BOOT_SECTORS;
    if (p1 + boot + INST_P2_MIN > room) {
        if (p1 + boot <= room)
            p1 = room - boot;                   /* no room for data: the root takes it */
        else {
            boot = 0;                           /* not even for the boot partition */
            if (p1 + INST_P2_MIN > room)
                p1 = room;
        }
    }
    if (p1 > MBR_MAX)
        p1 = MBR_MAX / INST_MIB * INST_MIB;
    if (need > p1 || need > MBR_MAX) {
        l->flat = 1;                            /* too small for the layout */
        return disk >= need ? 0 : -1;
    }

    l->p1_lba = INST_P1_LBA;
    l->p1 = p1;
    uint64_t at = INST_P1_LBA + p1;
    if (boot && at + boot <= disk && at <= MBR_MAX) {
        l->boot_lba = at;
        l->boot = boot;
        at += boot;
    }
    if (at < disk && disk - at >= INST_P2_MIN && at <= MBR_MAX) {
        l->p2_lba = at;
        l->p2 = disk - at > MBR_MAX ? MBR_MAX : disk - at;
    }
    return 0;
}

int inst_plan_gpt(uint64_t disk, uint64_t need, uint64_t root_mib, uint64_t root_pct,
                  struct inst_layout *l)
{
    memset(l, 0, sizeof *l);
    /* Usable: from the end of the primary GPT to before the backup. */
    uint64_t end = disk > 2 * PT_GPT_FIRST_USABLE ? disk - (PT_GPT_FIRST_USABLE - 1) : 0;
    uint64_t at;
    if (INST_V3_ROOT_LBA + need <= end) {
        l->bios_lba = INST_P1_LBA;
        l->bios = INST_BIOS_SECTORS;
        l->esp_lba = l->bios_lba + l->bios;
        l->esp = INST_ESP_SECTORS;
        l->boot_lba = l->esp_lba + l->esp;
        l->boot = INST_BOOT_SECTORS;
        at = INST_V3_ROOT_LBA;
    } else if (INST_P1_LBA + need <= end) {
        at = INST_P1_LBA;                       /* a root only: not bootable */
    } else {
        l->flat = 1;
        return disk >= need ? 0 : -1;
    }
    l->gpt = 1;

    uint64_t room = end - at;
    uint64_t p1 = root_mib ? root_mib * INST_MIB
                : root_pct ? disk / 100 * root_pct
                : disk / 10 > P1_DEFAULT_MIN ? disk / 10 : P1_DEFAULT_MIN;
    if (p1 < need)
        p1 = need;
    p1 = (p1 + INST_MIB - 1) / INST_MIB * INST_MIB;     /* whole MiB */
    if (p1 + INST_P2_MIN > room)
        p1 = room / INST_MIB * INST_MIB;        /* no room for data: the root takes it */
    if (p1 < need)
        p1 = room;
    l->p1_lba = at;
    l->p1 = p1;
    at += p1;
    if (end > at && end - at >= INST_P2_MIN) {
        l->p2_lba = at;
        l->p2 = end - at;
    }
    return 0;
}

int inst_gpt_table(const struct inst_layout *l, uint64_t disk, uint32_t signature,
                   const uint8_t random[96], pt_io_fn write, void *ctx, uint8_t mbr[512])
{
    struct pt_new p[5];
    memset(p, 0, sizeof p);
    p[0] = (struct pt_new){ .type = PT_GUID_LEPTOS_ROOT, .first = l->p1_lba, .count = l->p1,
                            .name = "LeptOS root" };
    if (l->p2)
        p[1] = (struct pt_new){ .type = PT_GUID_LINUX_FS, .first = l->p2_lba, .count = l->p2,
                                .name = "LeptOS data" };
    if (l->boot)
        p[2] = (struct pt_new){ .type = PT_GUID_LINUX_FS, .first = l->boot_lba, .count = l->boot,
                                .name = "LeptOS boot" };
    if (l->esp)
        p[3] = (struct pt_new){ .type = PT_GUID_ESP, .first = l->esp_lba, .count = l->esp,
                                .name = "EFI system partition" };
    if (l->bios)
        p[4] = (struct pt_new){ .type = PT_GUID_BIOS_BOOT, .first = l->bios_lba, .count = l->bios,
                                .name = "BIOS boot partition" };
    pt_guid disk_guid;
    for (int i = 0; i < 6; i++) {               /* random version-4 GUIDs */
        pt_guid *g = i == 0 ? &disk_guid : &p[i - 1].unique;
        memcpy(g->b, random + 16 * i, 16);
        g->b[7] = (uint8_t)((g->b[7] & 0x0F) | 0x40);
        g->b[8] = (uint8_t)((g->b[8] & 0x3F) | 0x80);
    }
    if (pt_gpt_write(write, ctx, disk, &disk_guid, p, 5, mbr) != 0)
        return -1;
    put32(mbr + 440, signature);
    mbr[444] = mbr[445] = 0;
    return 0;
}

int inst_read_layout(pt_io_fn read, void *ctx, uint64_t disk, struct inst_layout *l,
                     uint32_t *signature)
{
    static struct pt_table t;
    static struct pt_entry e;
    memset(l, 0, sizeof *l);
    int kind = pt_read(read, ctx, disk, &t);
    if (kind == -1)
        return -1;
    if (kind != PT_MBR && kind != PT_GPT)
        return 0;
    int r = pt_get(read, ctx, &t, 1, &e);
    if (r < 0)
        return -1;
    if (r == 0 || !pt_is_leptos_root(&e, kind))
        return 0;
    *signature = t.signature;
    l->p1_lba = e.first;
    l->p1 = e.count;
    if (kind == PT_MBR) {
        for (int n = 2; n <= 3; n++) {
            if (pt_get(read, ctx, &t, n, &e) != 1 || e.mbr_type != INST_TYPE_LINUX)
                continue;
            if (n == 2) { l->p2_lba = e.first; l->p2 = e.count; }
            else { l->boot_lba = e.first; l->boot = e.count; }
        }
        return 2;
    }
    l->gpt = 1;
    for (int n = 2; n <= 5; n++) {
        if (pt_get(read, ctx, &t, n, &e) != 1)
            continue;
        if (n == 2 && pt_guid_eq(&e.type, &PT_GUID_LINUX_FS)) { l->p2_lba = e.first; l->p2 = e.count; }
        if (n == 3 && pt_guid_eq(&e.type, &PT_GUID_LINUX_FS)) { l->boot_lba = e.first; l->boot = e.count; }
        if (n == 4 && pt_guid_eq(&e.type, &PT_GUID_ESP)) { l->esp_lba = e.first; l->esp = e.count; }
        if (n == 5 && pt_guid_eq(&e.type, &PT_GUID_BIOS_BOOT)) { l->bios_lba = e.first; l->bios = e.count; }
    }
    return 3;
}

/* One MBR entry: CHS fields say "use the LBA" (as for disks past 8 GiB). */
static void entry(uint8_t *e, int active, uint8_t type, uint64_t lba, uint64_t sectors)
{
    e[0] = active ? 0x80 : 0;
    e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;
    e[4] = type;
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
    put32(e + 8, (uint32_t)lba);
    put32(e + 12, (uint32_t)sectors);
}

void inst_mbr_table(const struct inst_layout *l, uint32_t signature, uint8_t mbr[512])
{
    put32(mbr + 440, signature);
    mbr[444] = mbr[445] = 0;
    memset(mbr + 446, 0, 64);
    entry(mbr + 446, 0, INST_TYPE_RATFS, l->p1_lba, l->p1);
    if (l->p2)
        entry(mbr + 462, 0, INST_TYPE_LINUX, l->p2_lba, l->p2);
    if (l->boot)
        entry(mbr + 478, 1, INST_TYPE_LINUX, l->boot_lba, l->boot);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
}

int inst_mbr_parse(const uint8_t mbr[512], struct inst_layout *l)
{
    memset(l, 0, sizeof *l);
    if (mbr[510] != 0x55 || mbr[511] != 0xAA || mbr[446 + 4] != INST_TYPE_RATFS)
        return 0;
    l->p1_lba = get32(mbr + 446 + 8);
    l->p1 = get32(mbr + 446 + 12);
    if (mbr[462 + 4] == INST_TYPE_LINUX) {
        l->p2_lba = get32(mbr + 462 + 8);
        l->p2 = get32(mbr + 462 + 12);
    }
    if (mbr[478 + 4] == INST_TYPE_LINUX) {
        l->boot_lba = get32(mbr + 478 + 8);
        l->boot = get32(mbr + 478 + 12);
    }
    return 1;
}

uint32_t inst_mbr_signature(const uint8_t mbr[512])
{
    return get32(mbr + 440);
}

int inst_grub_mbr(uint8_t mbr[512], const uint8_t boot_img[512], uint64_t core_lba)
{
    if (boot_img[510] != 0x55 || boot_img[511] != 0xAA)
        return -1;                              /* not a boot sector */
    uint8_t bpb[BOOT_BPB_END - BOOT_BPB_START];
    memcpy(bpb, mbr + BOOT_BPB_START, sizeof bpb);
    memcpy(mbr, boot_img, BOOT_CODE_END);
    memcpy(mbr + BOOT_BPB_START, bpb, sizeof bpb);
    for (int i = 0; i < 8; i++)                 /* where core.img starts */
        mbr[BOOT_KERNEL_SECTOR + i] = (uint8_t)(core_lba >> (8 * i));
    mbr[BOOT_BOOT_DRIVE] = 0xFF;
    mbr[BOOT_DRIVE_CHECK] = 0x90;
    mbr[BOOT_DRIVE_CHECK + 1] = 0x90;
    return 0;
}

uint64_t inst_core_sectors(uint64_t bytes)
{
    return (bytes + 511) / 512;
}

int inst_grub_core(uint8_t *core_img, uint64_t bytes, uint64_t core_lba, uint64_t room)
{
    uint64_t sectors = inst_core_sectors(bytes);
    if (sectors < 2 || sectors > room || sectors > 0xFFFF)
        return -1;                              /* does not fit where it goes */
    uint8_t *list = core_img + CORE_LIST;
    if (list[10] != (uint8_t)CORE_SEGMENT || list[11] != (uint8_t)(CORE_SEGMENT >> 8))
        return -1;                              /* not diskboot.img's blocklist */
    for (int i = 0; i < 8; i++)                 /* the rest: from the next sector ... */
        list[i] = (uint8_t)((core_lba + 1) >> (8 * i));
    list[8] = (uint8_t)(sectors - 1);           /* ... sectors - 1 of them */
    list[9] = (uint8_t)((sectors - 1) >> 8);
    memset(list - 12, 0, 12);                   /* the end of the list */
    return 0;
}

/* ---- grub.cfg ---- */

struct out {
    char *p;
    uint64_t size, len;
    int full;
};

static void add(struct out *o, const char *s)
{
    for (; *s; s++) {
        if (o->len + 1 >= o->size) {
            o->full = 1;
            return;
        }
        o->p[o->len++] = *s;
    }
}

static void add_hex32(struct out *o, uint32_t v)
{
    char h[9];
    for (int i = 0; i < 8; i++)
        h[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    h[8] = '\0';
    add(o, h);
}

int64_t inst_grub_cfg(char *out, uint64_t size, const char (*names)[32], int n,
                      uint32_t signature)
{
    struct out o = { out, size, 0, 0 };
    if (!size)
        return -1;
    int ram = 0;                        /* is the RAM drive among the modules? */
    for (int i = 0; i < n; i++) {
        const char *m = names[i];
        ram |= m[0] == 'd' && m[1] == 'r' && m[2] == 'i' && m[3] == 'v' && m[4] == 'e' && !m[5];
    }
    add(&o, "# LeptOS on this disk: written by the installer (leptinstall), which\n"
            "# copies the running system's boot modules into /boot. Run it again\n"
            "# (leptinstall update) rather than editing this file.\n"
            "set timeout=2\n"
            "set default=0\n"
            "insmod all_video\n"
            "\n"
            "# root= is this disk's MBR signature: the storage driver that finds it\n"
            "# serves the disk as \"disk\", the system's.\n"
            "function load_leptos {\n"
            "    multiboot2 /boot/kernel root=");
    add_hex32(&o, signature);
    add(&o, " $1\n");
    for (int i = 0; i < n; i++) {
        char name[32];
        memcpy(name, names[i], 32);
        name[31] = '\0';
        if (!name[0])
            continue;
        add(&o, "    module2 /boot/");
        add(&o, name);
        add(&o, " ");
        add(&o, name);
        add(&o, "\n");
    }
    add(&o, "}\n"
            "\n"
            "menuentry \"LeptOS\" {\n"
            "    load_leptos\n"
            "    boot\n"
            "}\n"
            "\n"
            "# " SAFE_COMMENT "\n"
            "menuentry \"LeptOS, safe mode\" {\n"
            "    load_leptos " SAFE_ARGS "\n"
            "    boot\n"
            "}\n");
    if (ram)
        add(&o, "\n"
                "# The same system from its RAM drive, with no disk used (the later\n"
                "# root=ram wins): to erase or reinstall this disk.\n"
                "menuentry \"LeptOS from RAM, disks untouched\" {\n"
                "    load_leptos root=ram\n"
                "    boot\n"
                "}\n");
    out[o.len] = '\0';
    return o.full ? -1 : (int64_t)o.len;
}

int64_t inst_grub_cfg_versions(char *out, uint64_t size, const struct inst_boot_entry *e, int n,
                               uint32_t signature)
{
    struct out o = { out, size, 0, 0 };
    if (!size)
        return -1;
    add(&o, "# LeptOS on this disk: written by the installer (leptinstall) and by\n"
            "# system patches (lpatch). Each version is in /boot/<version>/, the\n"
            "# newest first; the one before stays, to start if the new one does\n"
            "# not (then: sudo lpatch rollback). Do not edit: they rewrite it.\n"
            "set timeout=3\n"
            "set default=0\n"
            "insmod all_video\n");
    /* Each version, then the newest once more in safe mode. */
    for (int k = 0; k < n + (n > 0); k++) {
        int safe = k == n;
        if (safe)
            k = 0;
        add(&o, safe ? "\n# " SAFE_COMMENT "\n" : "\n");
        add(&o, "menuentry \"");
        add(&o, e[k].title);
        add(&o, safe ? ", safe mode\" {\n    multiboot2 " : "\" {\n    multiboot2 ");
        add(&o, e[k].dir);
        add(&o, "/kernel root=");
        add_hex32(&o, signature);
        add(&o, safe ? " " SAFE_ARGS "\n" : "\n");
        for (int i = 0; i < e[k].n; i++) {
            char name[32];
            memcpy(name, e[k].names[i], 32);
            name[31] = '\0';
            if (!name[0])
                continue;
            add(&o, "    module2 ");
            add(&o, e[k].dir);
            add(&o, "/");
            add(&o, name);
            add(&o, " ");
            add(&o, name);
            add(&o, "\n");
        }
        add(&o, "    boot\n}\n");
        if (safe)
            break;
    }
    out[o.len] = '\0';
    return o.full ? -1 : (int64_t)o.len;
}
