/*
 * parttable.c - MBR and GPT partition tables (see parttable.h).
 */

#include "parttable.h"

/* From the C library on the host, from rat.c on LeptOS. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

const pt_guid PT_GUID_LEPTOS_ROOT = {{ 0x8f, 0x06, 0x39, 0x4e, 0xc6, 0x71, 0xfd, 0x49,
                                       0x8b, 0x80, 0xae, 0xdb, 0x4b, 0x10, 0x89, 0x39 }};
const pt_guid PT_GUID_LINUX_FS    = {{ 0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
                                       0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4 }};
const pt_guid PT_GUID_MS_BASIC    = {{ 0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
                                       0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7 }};
const pt_guid PT_GUID_ESP         = {{ 0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
                                       0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b }};
const pt_guid PT_GUID_BIOS_BOOT   = {{ 0x48, 0x61, 0x68, 0x21, 0x49, 0x64, 0x6f, 0x6e,
                                       0x74, 0x4e, 0x65, 0x65, 0x64, 0x45, 0x46, 0x49 }};

#define MBR_TYPE_GPT   0xEE
#define MBR_TYPE_RATFS 0x7F

/* --- little helpers --------------------------------------------------- */

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

int pt_guid_eq(const pt_guid *a, const pt_guid *b)
{
    for (int i = 0; i < 16; i++)
        if (a->b[i] != b->b[i])
            return 0;
    return 1;
}

int pt_guid_zero(const pt_guid *g)
{
    for (int i = 0; i < 16; i++)
        if (g->b[i])
            return 0;
    return 1;
}

void pt_guid_text(const pt_guid *g, char out[37])
{
    /* The first three fields are stored little-endian, the rest as is. */
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    static const char hex[] = "0123456789abcdef";
    int o = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[o++] = '-';
        uint8_t v = g->b[order[i]];
        out[o++] = hex[v >> 4];
        out[o++] = hex[v & 15];
    }
    out[o] = '\0';
}

uint32_t pt_crc32(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

/* --- reading ---------------------------------------------------------- */

static uint8_t sector[PT_SECTOR];
static uint8_t chunk[PT_IO_MAX * PT_SECTOR];

/* Check the GPT header at `lba`; on success fill the GPT part of *t. */
static int gpt_header_ok(pt_io_fn read, void *ctx, uint64_t lba, struct pt_table *t)
{
    if (read(ctx, lba, 1, sector) < 0)
        return -1;
    const uint8_t *h = sector;
    if (memcmp(h, "EFI PART", 8) != 0)
        return 0;
    uint32_t hsize = le32(h + 12);
    if (hsize < 92 || hsize > PT_SECTOR)
        return 0;
    uint32_t crc = le32(h + 16);
    uint8_t copy[PT_SECTOR];
    memcpy(copy, h, hsize);
    put32(copy + 16, 0);
    if (pt_crc32(0, copy, hsize) != crc || le64(h + 24) != lba)
        return 0;

    uint64_t array = le64(h + 72);
    uint32_t count = le32(h + 80), size = le32(h + 84), array_crc = le32(h + 88);
    if (size < 128 || (size & (size - 1)) || count == 0 || count > 1024)
        return 0;
    uint64_t bytes = (uint64_t)count * size;
    uint64_t sectors = (bytes + PT_SECTOR - 1) / PT_SECTOR;
    if (array < 1 || array + sectors > t->disk_sectors)
        return 0;

    memcpy(t->disk_guid.b, h + 56, 16);
    t->first_usable = le64(h + 40);
    t->last_usable = le64(h + 48);
    t->array_lba = array;
    t->entry_size = size;
    t->entries = (int)count;

    /* The array's CRC covers exactly count x size bytes. */
    uint32_t c = 0;
    for (uint64_t s = 0; s < sectors; s += PT_IO_MAX) {
        uint32_t n = sectors - s < PT_IO_MAX ? (uint32_t)(sectors - s) : PT_IO_MAX;
        if (read(ctx, array + s, n, chunk) < 0)
            return -1;
        uint64_t take = bytes - s * PT_SECTOR;
        if (take > (uint64_t)n * PT_SECTOR)
            take = (uint64_t)n * PT_SECTOR;
        c = pt_crc32(c, chunk, (size_t)take);
    }
    return c == array_crc;
}

int pt_read(pt_io_fn read, void *ctx, uint64_t disk_sectors, struct pt_table *t)
{
    memset(t, 0, sizeof *t);
    t->disk_sectors = disk_sectors;
    if (read(ctx, 0, 1, sector) < 0)
        return -1;
    if (sector[510] != 0x55 || sector[511] != 0xAA)
        return PT_NONE;
    /* A volume boot sector ends in 55 AA too: a FAT, exFAT or NTFS
       filesystem on the whole disk (a "superfloppy", as many USB sticks
       come) has no table. Its jump instruction and its signature tell it
       from an MBR, whose boot code may jump the same way. */
    if ((sector[0] == 0xEB || sector[0] == 0xE9) &&
        (!memcmp(sector + 3, "EXFAT   ", 8) || !memcmp(sector + 3, "NTFS    ", 8) ||
         !memcmp(sector + 54, "FAT", 3) || !memcmp(sector + 82, "FAT32", 5)))
        return PT_NONE;
    t->signature = le32(sector + 440);

    int gpt = 0;
    for (int i = 0; i < 4; i++)
        if (sector[446 + i * 16 + 4] == MBR_TYPE_GPT)
            gpt = 1;
    if (!gpt) {
        t->kind = PT_MBR;
        t->entries = 4;
        return PT_MBR;
    }

    int r = gpt_header_ok(read, ctx, 1, t);
    if (r < 0)
        return -1;
    if (!r && disk_sectors > 1) {
        r = gpt_header_ok(read, ctx, disk_sectors - 1, t);
        if (r < 0)
            return -1;
        t->from_backup = 1;
    }
    if (!r)
        return -2;
    t->kind = PT_GPT;
    return PT_GPT;
}

int pt_get(pt_io_fn read, void *ctx, const struct pt_table *t, int n, struct pt_entry *e)
{
    memset(e, 0, sizeof *e);
    if (n < 1 || n > t->entries)
        return -1;

    if (t->kind == PT_MBR) {
        if (read(ctx, 0, 1, sector) < 0)
            return -1;
        const uint8_t *p = sector + 446 + (n - 1) * 16;
        e->active = p[0] == 0x80;
        e->mbr_type = p[4];
        e->first = le32(p + 8);
        e->count = le32(p + 12);
        return e->mbr_type && e->count && e->first && e->first < t->disk_sectors &&
               e->count <= t->disk_sectors - e->first;
    }
    if (t->kind != PT_GPT)
        return -1;

    uint64_t off = (uint64_t)(n - 1) * t->entry_size;
    if (read(ctx, t->array_lba + off / PT_SECTOR, 1, sector) < 0)
        return -1;
    const uint8_t *p = sector + off % PT_SECTOR;
    memcpy(e->type.b, p, 16);
    memcpy(e->unique.b, p + 16, 16);
    uint64_t first = le64(p + 32), last = le64(p + 40);
    e->attributes = le64(p + 48);
    for (int i = 0; i < 36; i++) {
        uint16_t ch = (uint16_t)(p[56 + 2 * i] | p[57 + 2 * i] << 8);
        if (!ch)
            break;
        e->name[i] = ch >= 0x20 && ch < 0x7F ? (char)ch : '?';
    }
    if (pt_guid_zero(&e->type) || first == 0 || last < first || last >= t->disk_sectors)
        return 0;
    e->first = first;
    e->count = last - first + 1;
    return 1;
}

int pt_is_leptos_root(const struct pt_entry *e, int kind)
{
    if (kind == PT_MBR)
        return e->mbr_type == MBR_TYPE_RATFS;
    if (kind == PT_GPT)
        return pt_guid_eq(&e->type, &PT_GUID_LEPTOS_ROOT);
    return 0;
}

/* --- writing ---------------------------------------------------------- */

static uint8_t array_buf[PT_GPT_ARRAY_SECTORS * PT_SECTOR];

static int write_run(pt_io_fn write, void *ctx, uint64_t lba, const uint8_t *buf, uint32_t sectors)
{
    for (uint32_t s = 0; s < sectors; s += PT_IO_MAX) {
        uint32_t n = sectors - s < PT_IO_MAX ? sectors - s : PT_IO_MAX;
        if (write(ctx, lba + s, n, (void *)(buf + (size_t)s * PT_SECTOR)) < 0)
            return -1;
    }
    return 0;
}

static void make_header(uint8_t *h, uint64_t my_lba, uint64_t alt_lba, uint64_t array_lba,
                        uint64_t disk_sectors, const pt_guid *disk_guid, uint32_t array_crc)
{
    memset(h, 0, PT_SECTOR);
    memcpy(h, "EFI PART", 8);
    put32(h + 8, 0x00010000);                       /* revision 1.0 */
    put32(h + 12, 92);
    put64(h + 24, my_lba);
    put64(h + 32, alt_lba);
    put64(h + 40, PT_GPT_FIRST_USABLE);
    put64(h + 48, disk_sectors - PT_GPT_FIRST_USABLE);
    memcpy(h + 56, disk_guid->b, 16);
    put64(h + 72, array_lba);
    put32(h + 80, PT_GPT_ENTRIES);
    put32(h + 84, 128);
    put32(h + 88, array_crc);
    put32(h + 16, pt_crc32(0, h, 92));
}

int pt_gpt_write(pt_io_fn write, void *ctx, uint64_t disk_sectors, const pt_guid *disk_guid,
                 const struct pt_new *parts, int n, uint8_t mbr[512])
{
    if (n < 0 || n > PT_GPT_ENTRIES || disk_sectors < 2 * PT_GPT_FIRST_USABLE + 1)
        return -2;
    uint64_t last_usable = disk_sectors - PT_GPT_FIRST_USABLE;

    memset(array_buf, 0, sizeof array_buf);
    for (int i = 0; i < n; i++) {
        const struct pt_new *p = &parts[i];
        if (pt_guid_zero(&p->type))
            continue;
        if (!p->count || p->first < PT_GPT_FIRST_USABLE || p->first > last_usable ||
            p->count - 1 > last_usable - p->first)
            return -2;
        for (int j = 0; j < i; j++) {               /* no two may overlap */
            const struct pt_new *q = &parts[j];
            if (!pt_guid_zero(&q->type) && p->first < q->first + q->count &&
                q->first < p->first + p->count)
                return -2;
        }
        uint8_t *e = array_buf + i * 128;
        memcpy(e, p->type.b, 16);
        memcpy(e + 16, p->unique.b, 16);
        put64(e + 32, p->first);
        put64(e + 40, p->first + p->count - 1);
        put64(e + 48, p->attributes);
        for (int c = 0; p->name && p->name[c] && c < 36; c++)
            e[56 + 2 * c] = (uint8_t)p->name[c];   /* ASCII as UTF-16LE */
    }
    uint32_t array_crc = pt_crc32(0, array_buf, sizeof array_buf);

    uint64_t backup_array = disk_sectors - 1 - PT_GPT_ARRAY_SECTORS;
    uint8_t h[PT_SECTOR];
    /* The backup first: if we stop half-way, the old primary still stands. */
    if (write_run(write, ctx, backup_array, array_buf, PT_GPT_ARRAY_SECTORS) < 0)
        return -1;
    make_header(h, disk_sectors - 1, 1, backup_array, disk_sectors, disk_guid, array_crc);
    if (write_run(write, ctx, disk_sectors - 1, h, 1) < 0)
        return -1;
    if (write_run(write, ctx, 2, array_buf, PT_GPT_ARRAY_SECTORS) < 0)
        return -1;
    make_header(h, 1, disk_sectors - 1, 2, disk_sectors, disk_guid, array_crc);
    if (write_run(write, ctx, 1, h, 1) < 0)
        return -1;

    /* The protective MBR's table: one 0xEE entry from sector 1 over the disk
       (all of it, or 2 TiB, what 32 bits can say). */
    memset(mbr + 446, 0, 64);
    uint8_t *e = mbr + 446;
    e[1] = 0x00; e[2] = 0x02; e[3] = 0x00;          /* CHS 0/0/2: sector 1 */
    e[4] = MBR_TYPE_GPT;
    e[5] = 0xFF; e[6] = 0xFF; e[7] = 0xFF;          /* CHS: beyond reach */
    put32(e + 8, 1);
    put32(e + 12, disk_sectors - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(disk_sectors - 1));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    return 0;
}
