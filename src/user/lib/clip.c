/*
 * clip.c - the clipboard's client side (clip.h).
 *
 * An item's data goes through a shared memory object the caller makes for
 * the one call, so nothing here needs a buffer: programs that start with a
 * 16 KiB stack call it from their event loops.
 */
#include "clip.h"
#include "rat.h"

static int64_t call(uint64_t srv, uint32_t op, uint32_t kind, uint64_t size,
                    uint64_t shm, uint64_t serial, struct clip_info *info)
{
    struct clip_call c = { op, kind, size, shm, serial };
    int64_t n = sys_call(srv, &c, sizeof c, info, sizeof *info);
    if (n < 0)
        return n;
    if (n < (int64_t)sizeof *info)      /* a refusal: only the reason (another
                                           user's; a clipd from before these calls) */
        return n >= (int64_t)sizeof info->status && info->status < 0 ? info->status : RAT_EINVAL;
    return info->status;
}

/* ---- putting -------------------------------------------------------------- */

/* Room for size bytes that clipd may read. */
static int64_t put_begin(size_t size, size_t max, uint64_t *srv, struct rat_shm *shm)
{
    if (size == 0)
        return RAT_EINVAL;
    if (size > max)
        return RAT_ENOSPC;
    int64_t r = sys_lookup("clip");
    if (r < 0)
        return r;
    *srv = (uint64_t)r;
    if ((r = sys_shm_create(size, shm)) < 0)
        return r;
    if ((r = sys_shm_grant(shm->id, *srv, 1)) < 0)
        sys_shm_unmap(shm->address);
    return r;
}

static int64_t put_end(uint64_t srv, struct rat_shm *shm, uint32_t kind, size_t size)
{
    struct clip_info info;
    int64_t r = call(srv, CLIP_PUT, kind, size, shm->id, 0, &info);
    sys_shm_unmap(shm->address);
    return r;
}

static int64_t put(uint32_t kind, const void *data, size_t size, size_t max)
{
    uint64_t srv;
    struct rat_shm shm;
    int64_t r = put_begin(size, max, &srv, &shm);
    if (r < 0)
        return r;
    memcpy((void *)shm.address, data, size);
    return put_end(srv, &shm, kind, size);
}

int64_t clip_set_text(const char *s, size_t n)
{
    return n == 0 ? clip_clear(0) : put(CLIP_KIND_TEXT, s, n, CLIP_TEXT_MAX);
}

int64_t clip_set_files(uint32_t kind, const char *paths, size_t size)
{
    if (kind != CLIP_KIND_COPY && kind != CLIP_KIND_CUT)
        return RAT_EINVAL;
    return put(kind, paths, size, CLIP_LIST_MAX);
}

int64_t clip_set_sound(const void *wav, size_t size)
{
    return put(CLIP_KIND_SOUND, wav, size, CLIP_DATA_MAX);
}

int64_t clip_set_image(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride)
{
    if (width == 0 || height == 0)
        return RAT_EINVAL;
    if (width > CLIP_SIDE_MAX || height > CLIP_SIDE_MAX)
        return RAT_ENOSPC;
    size_t row = (size_t)width * 4, size = sizeof(struct clip_image) + row * height;
    uint64_t srv;
    struct rat_shm shm;
    int64_t r = put_begin(size, CLIP_DATA_MAX, &srv, &shm);
    if (r < 0)
        return r;
    struct clip_image *im = (struct clip_image *)shm.address;
    im->width = width;
    im->height = height;
    uint8_t *to = (uint8_t *)(im + 1);
    for (uint32_t y = 0; y < height; y++)
        memcpy(to + y * row, rgba + y * (stride ? stride : row), row);
    return put_end(srv, &shm, CLIP_KIND_IMAGE, size);
}

int64_t clip_clear(uint64_t serial)
{
    struct clip_info info;
    int64_t srv = sys_lookup("clip");
    return srv < 0 ? srv : call((uint64_t)srv, CLIP_CLEAR, 0, 0, 0, serial, &info);
}

/* ---- reading -------------------------------------------------------------- */

int64_t clip_get_info(struct clip_info *info)
{
    int64_t srv = sys_lookup("clip");
    return srv < 0 ? srv : call((uint64_t)srv, CLIP_INFO, 0, 0, 0, 0, info);
}

static int wanted(uint32_t kind, uint32_t want)
{
    return kind != CLIP_KIND_NONE &&
           (want == CLIP_KIND_ANY || want == kind ||
            (want == CLIP_KIND_FILES && (kind == CLIP_KIND_COPY || kind == CLIP_KIND_CUT)));
}

int64_t clip_open(struct clip_data *d, uint32_t kind)
{
    int64_t srv = sys_lookup("clip");
    if (srv < 0)
        return srv;
    d->data = NULL;
    d->pixels = NULL;
    /* The item may change between asking its size and fetching it. */
    for (int tries = 0; tries < 8; tries++) {
        int64_t r = call((uint64_t)srv, CLIP_INFO, 0, 0, 0, 0, &d->info);
        if (r < 0)
            return r;
        if (!wanted(d->info.kind, kind))
            return 0;
        struct rat_shm shm;
        /* One byte more, so that a NUL follows (new memory is zeroed). */
        if ((r = sys_shm_create(d->info.size + 1, &shm)) < 0)
            return r;
        if ((r = sys_shm_grant(shm.id, (uint64_t)srv, 0)) == 0)
            r = call((uint64_t)srv, CLIP_FETCH, 0, d->info.size, shm.id, d->info.serial, &d->info);
        if (r == 0) {
            d->data = (void *)shm.address;
            if (d->info.kind == CLIP_KIND_IMAGE)
                d->pixels = (uint8_t *)d->data + sizeof(struct clip_image);
            return d->info.kind;
        }
        sys_shm_unmap(shm.address);
        if (r != RAT_EAGAIN)
            return r;
    }
    return RAT_EAGAIN;
}

void clip_close(struct clip_data *d)
{
    if (d->data)
        sys_shm_unmap((uint64_t)d->data);
    d->data = NULL;
    d->pixels = NULL;
}

const char *clip_next_path(const struct clip_data *d, const char *p)
{
    const char *first = d->data;
    p = p ? p + strlen(p) + 1 : first;
    return p < first + d->info.size ? p : NULL;
}

int64_t clip_get_text(char *out, size_t sz)
{
    struct clip_data d;
    if (!sz || clip_open(&d, CLIP_KIND_TEXT) != CLIP_KIND_TEXT)
        return -1;
    const char *t = d.data;
    size_t n = d.info.size;
    if (n > sz - 1) {
        n = sz - 1;
        while (n > 0 && ((unsigned char)t[n] & 0xC0) == 0x80)
            n--;                        /* not half a character */
    }
    memcpy(out, t, n);
    out[n] = '\0';
    clip_close(&d);
    return (int64_t)n;
}
