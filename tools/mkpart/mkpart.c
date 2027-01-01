/*
 * mkpart - wrap one or more filesystem images into a partitioned disk image.
 * Each input becomes a partition, aligned to a 1 MiB boundary, the way a
 * real partitioned disk is laid out. Runs on the build host.
 *
 *   mkpart <out.img> <partition.img>[:type] ...          MBR, 1 to 4
 *   mkpart --gpt <out.img> <partition.img>[:type] ...    GPT, 1 to 16
 *
 * MBR: type is the partition type byte in hex: 7f (the default) for RatFS,
 * 83 for a Linux filesystem (ext2).
 * GPT: type is root (the default: LeptOS's RatFS root), linux, esp or bios.
 * The disk and partition GUIDs are made from the output's name, so the same
 * build makes the same image. The table is written with lib/parttable, the
 * code LeptOS reads it with.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "parttable.h"

#define SECTOR 512
#define ALIGN  2048                 /* 1 MiB, in sectors */
#define MAXP   16
#define TYPE_RATFS 0x7F             /* "experimental": ours */

static void die(const char *m)
{
    fprintf(stderr, "mkpart: %s\n", m);
    exit(1);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint8_t *img;
static uint64_t img_sectors;

static int img_write(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    (void)ctx;
    if (lba + count > img_sectors)
        return -1;
    memcpy(img + lba * SECTOR, buf, (size_t)count * SECTOR);
    return 0;
}

/* A GUID from a seed: random-looking, the same every build. */
static pt_guid make_guid(const char *seed, uint32_t n)
{
    pt_guid g;
    uint32_t c = pt_crc32(0, seed, strlen(seed));
    for (int i = 0; i < 4; i++) {
        uint32_t v = pt_crc32(c, &n, sizeof n) ^ (uint32_t)i * 0x9E3779B9u;
        c = v;
        put_le32(g.b + 4 * i, v);
    }
    g.b[7] = (uint8_t)((g.b[7] & 0x0F) | 0x40);    /* "version 4" */
    g.b[8] = (uint8_t)((g.b[8] & 0x3F) | 0x80);    /* the RFC 4122 variant */
    return g;
}

int main(int argc, char **argv)
{
    int gpt = argc > 1 && strcmp(argv[1], "--gpt") == 0;
    if (gpt) {
        argv++;
        argc--;
    }
    int max = gpt ? MAXP : 4;
    if (argc < 3 || argc - 2 > max)
        die("usage: mkpart [--gpt] <out.img> <partition.img>[:type] ... (MBR 1-4, GPT 1-16)");
    int nparts = argc - 2;

    uint8_t *data[MAXP];
    long size[MAXP];
    uint64_t lba[MAXP], sectors[MAXP];
    uint8_t type[MAXP];
    const pt_guid *gtype[MAXP];
    uint64_t start = ALIGN;                 /* first partition at 1 MiB */

    for (int i = 0; i < nparts; i++) {
        char *name = argv[2 + i];
        type[i] = TYPE_RATFS;
        gtype[i] = &PT_GUID_LEPTOS_ROOT;
        char *colon = strrchr(name, ':');
        if (colon && colon[1] && !strchr(colon, '/')) {
            const char *t = colon + 1;
            if (gpt) {
                if (!strcmp(t, "root"))       gtype[i] = &PT_GUID_LEPTOS_ROOT;
                else if (!strcmp(t, "linux")) gtype[i] = &PT_GUID_LINUX_FS;
                else if (!strcmp(t, "esp"))   gtype[i] = &PT_GUID_ESP;
                else if (!strcmp(t, "bios"))  gtype[i] = &PT_GUID_BIOS_BOOT;
                else die("a GPT partition type is root, linux, esp or bios");
            } else {
                if (strspn(t, "0123456789abcdefABCDEF") != strlen(t))
                    die("an MBR partition type is a hex byte, 01 to ff");
                unsigned long v = strtoul(t, NULL, 16);
                if (v == 0 || v > 0xFF)
                    die("an MBR partition type is a hex byte, 01 to ff");
                type[i] = (uint8_t)v;
            }
            *colon = '\0';
        }
        FILE *f = fopen(name, "rb");
        if (!f)
            die("cannot open a partition image");
        fseek(f, 0, SEEK_END);
        size[i] = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size[i] <= 0)
            die("a partition image is empty");
        data[i] = malloc((size_t)size[i]);
        if (!data[i] || fread(data[i], 1, (size_t)size[i], f) != (size_t)size[i])
            die("cannot read a partition image");
        fclose(f);
        sectors[i] = (uint64_t)((size[i] + SECTOR - 1) / SECTOR);
        lba[i] = start;
        start = ((lba[i] + sectors[i] + ALIGN - 1) / ALIGN) * ALIGN;
    }

    /* A GPT needs room for its backup at the end: one more MiB. */
    img_sectors = gpt ? start + ALIGN : start;
    if (!gpt && img_sectors > 0xFFFFFFFFull)
        die("too big for an MBR");
    img = calloc(img_sectors, SECTOR);
    if (!img)
        die("out of memory");

    if (gpt) {
        struct pt_new parts[MAXP];
        memset(parts, 0, sizeof parts);
        for (int i = 0; i < nparts; i++) {
            parts[i].type = *gtype[i];
            parts[i].unique = make_guid(argv[1], (uint32_t)i + 1);
            parts[i].first = lba[i];
            parts[i].count = sectors[i];
            parts[i].name = gtype[i] == &PT_GUID_ESP ? "EFI system partition" :
                            gtype[i] == &PT_GUID_BIOS_BOOT ? "BIOS boot partition" :
                            gtype[i] == &PT_GUID_LEPTOS_ROOT ? "LeptOS root" : "data";
        }
        pt_guid disk = make_guid(argv[1], 0);
        if (pt_gpt_write(img_write, NULL, img_sectors, &disk, parts, nparts, img) != 0)
            die("cannot write the GPT");
    } else {
        for (int i = 0; i < nparts; i++) {
            uint8_t *e = img + 446 + i * 16;    /* partition table entry */
            e[0] = 0x00;                        /* not bootable */
            e[4] = type[i];                     /* 0x7F RatFS, 0x83 ext2 */
            put_le32(e + 8, (uint32_t)lba[i]);  /* first sector (LBA) */
            put_le32(e + 12, (uint32_t)sectors[i]);
            /* CHS fields (1-3, 5-7) left zero: LBA-based readers ignore them. */
        }
        img[510] = 0x55;                        /* boot signature */
        img[511] = 0xAA;
    }

    for (int i = 0; i < nparts; i++)
        memcpy(img + (size_t)lba[i] * SECTOR, data[i], (size_t)size[i]);

    FILE *o = fopen(argv[1], "wb");
    if (!o || fwrite(img, 1, (size_t)img_sectors * SECTOR, o) != (size_t)img_sectors * SECTOR)
        die("cannot write the output image");
    fclose(o);

    fprintf(stderr, "mkpart: %s: %s, %llu sectors, %d partition(s)", argv[1], gpt ? "GPT" : "MBR",
            (unsigned long long)img_sectors, nparts);
    for (int i = 0; i < nparts; i++)
        fprintf(stderr, "; p%d LBA %llu, %llu sectors", i + 1,
                (unsigned long long)lba[i], (unsigned long long)sectors[i]);
    fprintf(stderr, "\n");
    return 0;
}
