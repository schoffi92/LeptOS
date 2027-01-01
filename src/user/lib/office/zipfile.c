/*
 * zipfile.c - zip archives, read and written (officefile.h).
 *
 * The archive is kept in memory whole: documents are small. Stored and
 * deflated files, no encryption, no zip64 (nothing over 4 GiB).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <zlib.h>

#include "officefile.h"

#define FILE_MAX_SIZE (512u * 1024 * 1024)      /* unpacked: more is a trap */

struct entry { char *name; uint32_t crc, packed, size, at; uint16_t method, flags; };

struct OfZip {
    uint8_t *d;
    size_t size;
    struct entry *e;
    int n;
};

static uint32_t rd16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }

/* Takes d over. */
static OfZip *take(uint8_t *d, size_t size)
{
    OfZip *z = calloc(1, sizeof *z);
    long end = -1;
    /* The end record is in the last 64 KiB and 22 bytes. */
    for (long i = (long)size - 22; z && i >= 0 && i >= (long)size - 65557 && end < 0; i--)
        if (rd32(d + i) == 0x06054b50)
            end = i;
    if (!z || end < 0) {
        free(z);
        free(d);
        return NULL;
    }
    z->d = d;
    z->size = size;
    int n = (int)rd16(d + end + 10);
    size_t at = rd32(d + end + 16);
    z->e = calloc((size_t)n + 1, sizeof *z->e);
    for (int i = 0; z->e && i < n && at + 46 <= size && rd32(d + at) == 0x02014b50; i++) {
        const uint8_t *p = d + at;
        size_t len = rd16(p + 28);
        if (at + 46 + len > size)
            break;
        struct entry *e = &z->e[z->n];
        *e = (struct entry){ strndup((const char *)p + 46, len), rd32(p + 16), rd32(p + 20), rd32(p + 24), rd32(p + 42),
                             (uint16_t)rd16(p + 10), (uint16_t)rd16(p + 8) };
        for (char *s = e->name; s && *s; s++)
            if (*s == '\\')             /* some writers do */
                *s = '/';
        z->n += e->name != NULL;
        at += 46 + len + rd16(p + 30) + rd16(p + 32);
    }
    if (!z->n) {
        of_zip_close(z);
        return NULL;
    }
    return z;
}

OfZip *of_zip_memory(const void *data, size_t size)
{
    uint8_t *d = size >= 22 ? malloc(size) : NULL;
    if (!d)
        return NULL;
    memcpy(d, data, size);
    return take(d, size);
}

OfZip *of_zip_open(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    long n = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    uint8_t *d = n >= 22 ? malloc((size_t)n) : NULL;
    if (d && (fseek(f, 0, SEEK_SET) != 0 || fread(d, 1, (size_t)n, f) != (size_t)n)) {
        free(d);
        d = NULL;
    }
    fclose(f);
    return d ? take(d, (size_t)n) : NULL;
}

void of_zip_close(OfZip *z)
{
    if (!z)
        return;
    for (int i = 0; i < z->n; i++)
        free(z->e[i].name);
    free(z->e);
    free(z->d);
    free(z);
}

int of_zip_count(const OfZip *z) { return z->n; }
const char *of_zip_name(const OfZip *z, int i) { return i >= 0 && i < z->n ? z->e[i].name : NULL; }

uint8_t *of_zip_read(OfZip *z, const char *name, size_t *size)
{
    const struct entry *e = NULL;
    while (*name == '/')
        name++;
    for (int i = 0; i < z->n && !e; i++)
        if (!strcmp(z->e[i].name, name))
            e = &z->e[i];
    if (!e || e->flags & 1 || e->size > FILE_MAX_SIZE || (size_t)e->at + 30 > z->size || rd32(z->d + e->at) != 0x04034b50)
        return NULL;
    size_t at = (size_t)e->at + 30 + rd16(z->d + e->at + 26) + rd16(z->d + e->at + 28);
    if (at > z->size || e->packed > z->size - at || e->size / 1040 > e->packed)     /* (deflate gives 1032 to one at most) */
        return NULL;
    uint8_t *out = malloc((size_t)e->size + 1);
    int ok = out != NULL;
    if (ok && e->method == 0) {
        ok = e->packed == e->size;
        if (ok)
            memcpy(out, z->d + at, e->size);
    } else if (ok && e->method == 8) {
        z_stream s = { .next_in = z->d + at, .avail_in = e->packed, .next_out = out, .avail_out = e->size };
        ok = inflateInit2(&s, -15) == Z_OK;
        if (ok) {
            uint8_t none;               /* (an empty file still has an end to read) */
            if (!e->size) {
                s.next_out = &none;
                s.avail_out = 1;
            }
            ok = inflate(&s, Z_FINISH) == Z_STREAM_END && s.total_out == e->size;
            inflateEnd(&s);
        }
    } else {
        ok = 0;
    }
    if (!ok || crc32(0, out, e->size) != e->crc) {
        free(out);
        return NULL;
    }
    out[e->size] = 0;
    if (size)
        *size = e->size;
    return out;
}

/* ---- Writing ------------------------------------------------------------------- */

struct OfZipOut { FILE *f; char *path; struct entry *e; int n, cap, failed; };

static void wr16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void wr32(uint8_t *p, uint32_t v)
{
    wr16(p, v & 0xFFFF);
    wr16(p + 2, v >> 16);
}

OfZipOut *of_zip_create(const char *path)
{
    OfZipOut *z = calloc(1, sizeof *z);
    if (z && ((z->path = strdup(path)) == NULL || (z->f = fopen(path, "wb")) == NULL)) {
        free(z->path);
        free(z);
        z = NULL;
    }
    return z;
}

/* What a file's two headers have in common, from "version needed" on. */
static void common(uint8_t *p, const struct entry *e)
{
    wr16(p, 20);
    wr16(p + 2, 0x0800);                /* the name is UTF-8 */
    wr16(p + 4, e->method);
    wr16(p + 6, 0);
    wr16(p + 8, 0x21);                  /* 1980-01-01: the same data give the same file */
    wr32(p + 10, e->crc);
    wr32(p + 14, e->packed);
    wr32(p + 18, e->size);
    wr16(p + 22, (uint32_t)strlen(e->name));
    wr16(p + 24, 0);
}

int of_zip_add(OfZipOut *z, const char *name, const void *data, size_t size, int compress)
{
    if (z->n == z->cap) {
        int cap = z->cap ? z->cap * 2 : 16;
        struct entry *v = realloc(z->e, (size_t)cap * sizeof *v);
        if (!v) {
            z->failed = 1;
            return -1;
        }
        z->e = v;
        z->cap = cap;
    }
    uint8_t *packed = NULL;
    z_stream s = { 0 };
    if (size > FILE_MAX_SIZE) {
        z->failed = 1;
        return -1;
    }
    if (compress && deflateInit2(&s, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
        uLong most = deflateBound(&s, (uLong)size);
        packed = malloc(most);
        s.next_in = (Bytef *)(uintptr_t)data;
        s.avail_in = (uInt)size;
        s.next_out = packed;
        s.avail_out = (uInt)most;
        if (packed && (deflate(&s, Z_FINISH) != Z_STREAM_END || s.total_out >= size)) {
            free(packed);
            packed = NULL;
        }
        deflateEnd(&s);
    }
    struct entry e = { strdup(name), (uint32_t)crc32(0, data, (uInt)size), packed ? (uint32_t)s.total_out : (uint32_t)size,
                       (uint32_t)size, (uint32_t)ftell(z->f), packed ? 8 : 0, 0 };
    uint8_t h[30];
    if (!e.name) {
        free(packed);
        z->failed = 1;
        return -1;
    }
    wr32(h, 0x04034b50);
    common(h + 4, &e);
    z->e[z->n++] = e;
    int ok = fwrite(h, 1, sizeof h, z->f) == sizeof h && fwrite(name, 1, strlen(name), z->f) == strlen(name) &&
             fwrite(packed ? packed : data, 1, e.packed, z->f) == e.packed;
    free(packed);
    z->failed |= !ok;
    return ok ? 0 : -1;
}

int of_zip_finish(OfZipOut *z)
{
    long at = ftell(z->f);
    for (int i = 0; i < z->n; i++) {
        uint8_t h[46] = { 0 };
        wr32(h, 0x02014b50);
        wr16(h + 4, 20);
        common(h + 6, &z->e[i]);
        wr32(h + 42, z->e[i].at);
        fwrite(h, 1, sizeof h, z->f);
        fputs(z->e[i].name, z->f);
    }
    uint8_t end[22] = { 0 };
    wr32(end, 0x06054b50);
    wr16(end + 8, (uint32_t)z->n);
    wr16(end + 10, (uint32_t)z->n);
    wr32(end + 12, (uint32_t)(ftell(z->f) - at));
    wr32(end + 16, (uint32_t)at);
    fwrite(end, 1, sizeof end, z->f);
    int bad = z->failed || at < 0 || ferror(z->f);
    bad = fclose(z->f) != 0 || bad;
    if (bad)
        unlink(z->path);
    for (int i = 0; i < z->n; i++)
        free(z->e[i].name);
    free(z->e);
    free(z->path);
    free(z);
    return bad ? -1 : 0;
}
