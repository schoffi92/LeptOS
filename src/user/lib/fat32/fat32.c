/*
 * fat32.c - a FAT32 volume with a given set of files (see fat32.h).
 */

#include "fat32.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#define SECTOR      512
#define RESERVED    32
#define NFATS       2
#define MIN_CLUSTERS 65525u         /* fewer, and it would be FAT16 */
#define MAX_CLUSTERS 0x0FFFFFF5u
#define EOC         0x0FFFFFFFu     /* end of a cluster chain */
#define ROOT_CLUSTER 2

#define ATTR_DIR    0x10
#define ATTR_ARCH   0x20
#define ATTR_LABEL  0x08

/* 2027-01-01 00:00:00 in DOS form. */
#define DOS_DATE    ((uint16_t)((2027 - 1980) << 9 | 1 << 5 | 1))
#define DOS_TIME    0

struct node {
    uint8_t name[11];               /* 8.3, space padded */
    int dir;
    int parent;                     /* index; -1: in the root */
    uint32_t cluster, clusters;     /* where its data is: a run of clusters */
    uint64_t size;
    const uint8_t *data;
};

static struct node nodes[FAT32_MAX_NODES];
static int nnodes;
static uint8_t buf[FAT32_IO_MAX * SECTOR];

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

/* One path component into 8.3 form. */
static int short_name(const char *s, size_t len, uint8_t out[11])
{
    static const char ok[] = "$%'-_@~`!(){}^#&";
    memset(out, ' ', 11);
    size_t dot = len;
    for (size_t i = 0; i < len; i++)
        if (s[i] == '.') {
            if (dot != len)
                return -3;              /* two dots */
            dot = i;
        }
    if (dot == 0 || dot > 8 || (dot < len && len - dot - 1 > 3) || (dot < len && len - dot - 1 == 0))
        return -3;
    for (size_t i = 0; i < len; i++) {
        if (i == dot)
            continue;
        char c = s[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        int good = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        for (const char *o = ok; !good && *o; o++)
            good = c == *o;
        if (!good)
            return -3;
        out[i < dot ? i : 8 + (i - dot - 1)] = (uint8_t)c;
    }
    return 0;
}

static int same_name(const uint8_t *a, const uint8_t *b)
{
    for (int i = 0; i < 11; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* Add a path's directories (once each) and the file at its end. */
static int add_path(const struct fat32_file *f)
{
    const char *p = f->path;
    int parent = -1;
    while (*p) {
        const char *end = p;
        while (*end && *end != '/')
            end++;
        uint8_t name[11];
        int r = short_name(p, (size_t)(end - p), name);
        if (r < 0)
            return r;
        int last = *end == '\0';
        int found = -1;
        for (int i = 0; i < nnodes; i++)
            if (nodes[i].parent == parent && same_name(nodes[i].name, name))
                found = i;
        if (found >= 0) {
            if (last || !nodes[found].dir)
                return -3;              /* the same file twice, or a file used as a directory */
            parent = found;
        } else {
            if (nnodes == FAT32_MAX_NODES)
                return -4;
            struct node *n = &nodes[nnodes];
            memset(n, 0, sizeof *n);
            memcpy(n->name, name, 11);
            n->dir = !last;
            n->parent = parent;
            if (last) {
                n->size = f->size;
                n->data = f->data;
            }
            parent = nnodes++;
        }
        p = last ? end : end + 1;
    }
    return 0;
}

static uint32_t fat_entry(uint32_t c)
{
    if (c == 0)
        return 0x0FFFFFF8u;             /* the media byte, F8 */
    if (c == 1)
        return EOC;
    if (c == ROOT_CLUSTER)
        return EOC;
    for (int i = 0; i < nnodes; i++) {
        const struct node *n = &nodes[i];
        if (n->clusters && c >= n->cluster && c < n->cluster + n->clusters)
            return c + 1 == n->cluster + n->clusters ? EOC : c + 1;
    }
    return 0;
}

static void dir_entry(uint8_t *e, const uint8_t name[11], uint8_t attr, uint32_t cluster, uint32_t size)
{
    memcpy(e, name, 11);
    e[11] = attr;
    put16(e + 14, DOS_TIME);
    put16(e + 16, DOS_DATE);
    put16(e + 18, DOS_DATE);
    put16(e + 20, (uint16_t)(cluster >> 16));
    put16(e + 22, DOS_TIME);
    put16(e + 24, DOS_DATE);
    put16(e + 26, (uint16_t)cluster);
    put32(e + 28, size);
}

int fat32_format(fat32_io_fn write, void *ctx, uint64_t sectors, uint32_t hidden,
                 const char *label, uint32_t volume_id,
                 const struct fat32_file *files, int nfiles)
{
    if (sectors > 0xFFFFFFFFull || sectors < RESERVED + 64)
        return -2;
    uint32_t total = (uint32_t)sectors;

    /* The largest cluster (up to 4 KiB) that still makes it FAT32. */
    uint32_t spc = 0, fatsz = 0, clusters = 0;
    for (uint32_t s = 8; s >= 1 && !spc; s /= 2) {
        uint32_t fs = (uint32_t)(((uint64_t)(total - RESERVED) / s + 2) * 4 / SECTOR + 1);
        for (int k = 0; k < 4; k++) {   /* the FAT's size and the data area settle */
            uint32_t data = total - RESERVED - NFATS * fs;
            uint32_t c = data / s;
            fs = (uint32_t)(((uint64_t)c + 2) * 4 + SECTOR - 1) / SECTOR;
        }
        uint32_t c = (total - RESERVED - NFATS * fs) / s;
        if (c >= MIN_CLUSTERS && c <= MAX_CLUSTERS) {
            spc = s;
            fatsz = fs;
            clusters = c;
        }
    }
    if (!spc)
        return -2;
    uint32_t cbytes = spc * SECTOR;
    uint32_t per_dir = cbytes / 32;     /* entries in one directory cluster */
    uint32_t data_start = RESERVED + NFATS * fatsz;

    /* The tree, then the clusters: root, directories, files. */
    nnodes = 0;
    for (int i = 0; i < nfiles; i++) {
        int r = add_path(&files[i]);
        if (r < 0)
            return r;
    }
    uint32_t next = ROOT_CLUSTER + 1;
    uint32_t in_root = 1;               /* the volume label */
    for (int i = 0; i < nnodes; i++) {
        uint32_t children = 2;          /* "." and ".." */
        for (int j = 0; j < nnodes; j++)
            children += nodes[j].parent == i;
        if (nodes[i].parent < 0)
            in_root++;
        if (nodes[i].dir) {
            if (children > per_dir)
                return -4;
            nodes[i].cluster = next++;
            nodes[i].clusters = 1;
        }
    }
    if (in_root > per_dir)
        return -4;
    for (int i = 0; i < nnodes; i++) {
        if (nodes[i].dir || !nodes[i].size)
            continue;
        if (nodes[i].size > 0xFFFFFFFFull)
            return -5;
        uint64_t n = (nodes[i].size + cbytes - 1) / cbytes;
        if (n > (uint64_t)clusters + 2 - next)
            return -5;
        nodes[i].cluster = next;
        nodes[i].clusters = (uint32_t)n;
        next += (uint32_t)n;
    }

    /* The boot sector, and FSInfo. */
    uint8_t label11[11];
    memset(label11, ' ', 11);
    const char *lb = label ? label : "NO NAME";
    for (int i = 0; i < 11 && lb[i]; i++)
        label11[i] = (uint8_t)(lb[i] >= 'a' && lb[i] <= 'z' ? lb[i] - 'a' + 'A' : lb[i]);

    static uint8_t reserved[RESERVED * SECTOR];
    memset(reserved, 0, sizeof reserved);
    uint8_t *b = reserved;
    b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90;          /* jmp over the BPB */
    memcpy(b + 3, "LEPTOS  ", 8);
    put16(b + 11, SECTOR);
    b[13] = (uint8_t)spc;
    put16(b + 14, RESERVED);
    b[16] = NFATS;
    b[21] = 0xF8;                                   /* a fixed disk */
    put16(b + 24, 63);
    put16(b + 26, 255);
    put32(b + 28, hidden);
    put32(b + 32, total);
    put32(b + 36, fatsz);
    put32(b + 44, ROOT_CLUSTER);
    put16(b + 48, 1);                               /* FSInfo */
    put16(b + 50, 6);                               /* the boot sector's copy */
    b[64] = 0x80;
    b[66] = 0x29;                                   /* the next three fields are valid */
    put32(b + 67, volume_id);
    memcpy(b + 71, label11, 11);
    memcpy(b + 82, "FAT32   ", 8);
    b[90] = 0xCD; b[91] = 0x18;                     /* int 18h: "not a boot disk" */
    b[510] = 0x55; b[511] = 0xAA;

    uint8_t *fsi = reserved + SECTOR;
    put32(fsi, 0x41615252);
    put32(fsi + 484, 0x61417272);
    put32(fsi + 488, clusters + 2 - next);          /* free clusters */
    put32(fsi + 492, next);                         /* where to look first */
    put32(fsi + 508, 0xAA550000);
    memcpy(reserved + 6 * SECTOR, reserved, 2 * SECTOR);

    for (uint32_t s = 0; s < RESERVED; s += FAT32_IO_MAX)
        if (write(ctx, s, FAT32_IO_MAX, reserved + (size_t)s * SECTOR) < 0)
            return -1;

    /* Both FATs, a few sectors at a time. */
    for (int copy = 0; copy < NFATS; copy++) {
        for (uint32_t s = 0; s < fatsz; s += FAT32_IO_MAX) {
            uint32_t n = fatsz - s < FAT32_IO_MAX ? fatsz - s : FAT32_IO_MAX;
            for (uint32_t i = 0; i < n * SECTOR / 4; i++) {
                uint32_t c = (s * SECTOR / 4) + i;
                put32(buf + 4 * i, c < clusters + 2 ? fat_entry(c) : 0);
            }
            if (write(ctx, RESERVED + copy * fatsz + s, n, buf) < 0)
                return -1;
        }
    }

    /* The directories: the root first, then the others. */
    for (int d = -1; d < nnodes; d++) {
        if (d >= 0 && !nodes[d].dir)
            continue;
        memset(buf, 0, cbytes);
        uint8_t *e = buf;
        uint32_t own = d < 0 ? ROOT_CLUSTER : nodes[d].cluster;
        if (d < 0) {
            dir_entry(e, label11, ATTR_LABEL, 0, 0);
            e += 32;
        } else {
            static const uint8_t dot[11] = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
            static const uint8_t dotdot[11] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
            int up = nodes[d].parent;
            dir_entry(e, dot, ATTR_DIR, own, 0);
            dir_entry(e + 32, dotdot, ATTR_DIR, up < 0 ? 0 : nodes[up].cluster, 0);
            e += 64;
        }
        for (int i = 0; i < nnodes; i++) {
            if (nodes[i].parent != d)
                continue;
            const struct node *n = &nodes[i];
            dir_entry(e, n->name, n->dir ? ATTR_DIR : ATTR_ARCH, n->cluster,
                      n->dir ? 0 : (uint32_t)n->size);
            e += 32;
        }
        if (write(ctx, data_start + (uint64_t)(own - 2) * spc, spc, buf) < 0)
            return -1;
    }

    /* The files' data, a cluster at a time (the last one padded). */
    for (int i = 0; i < nnodes; i++) {
        const struct node *n = &nodes[i];
        if (n->dir)
            continue;
        for (uint32_t c = 0; c < n->clusters; c++) {
            uint64_t off = (uint64_t)c * cbytes;
            uint64_t take = n->size - off < cbytes ? n->size - off : cbytes;
            memset(buf, 0, cbytes);
            memcpy(buf, n->data + off, (size_t)take);
            if (write(ctx, data_start + (uint64_t)(n->cluster + c - 2) * spc, spc, buf) < 0)
                return -1;
        }
    }
    return 0;
}
