/*
 * clipd - the system clipboard server (clip.h, docs/clipboard.md).
 *
 * Registers the name "clip" and holds one item: text, a list of files, an
 * image or a sound. Because it lives here, what one window copies another
 * can paste, also after the first program has ended. clipd touches no
 * files: a list of files is only their names.
 *
 *   clipd UID GID       the session's user and group
 *
 * The name is a system one, which only root may register (another user's
 * program could take it first and be handed what is copied). So the
 * greeter starts clipd as root and says whose session it is; clipd takes
 * the name and becomes that user. It answers that user and root; the
 * kernel says who calls.
 *
 * Data comes and goes in shared memory the caller made. An item is copied
 * into memory of clipd's own first and checked there, where the caller can
 * no longer change it.
 */

#include "rat.h"
#include "clip.h"

static struct {
    struct clip_info info;              /* status is always 0 */
    uint8_t *data;                      /* a shared memory object nobody else
                                           has, or NULL when empty */
} item;

static void drop(void)
{
    if (item.data)
        sys_shm_unmap((uint64_t)item.data);
    uint64_t serial = item.info.serial + 1;
    memset(&item, 0, sizeof item);
    item.info.serial = serial;
}

/* Whether the data is what its kind says; fills in count, width, height. */
static int64_t check(struct clip_info *in, const uint8_t *data)
{
    if (in->kind == CLIP_KIND_TEXT) {
        for (uint64_t i = 0; i < in->size; i++)
            if (!data[i])
                return RAT_EINVAL;
    } else if (in->kind == CLIP_KIND_COPY || in->kind == CLIP_KIND_CUT) {
        if (data[in->size - 1])
            return RAT_EINVAL;
        for (uint64_t i = 0; i < in->size;) {
            uint64_t n = strlen((const char *)data + i);
            if (data[i] != '/' || n >= CLIP_PATH_MAX)
                return RAT_EINVAL;
            if (++in->count > CLIP_FILES_MAX)
                return RAT_ENOSPC;
            i += n + 1;
        }
    } else if (in->kind == CLIP_KIND_IMAGE) {
        const struct clip_image *im = (const struct clip_image *)data;
        if (in->size < sizeof *im || !im->width || !im->height ||
            im->width > CLIP_SIDE_MAX || im->height > CLIP_SIDE_MAX ||
            in->size != sizeof *im + (uint64_t)im->width * im->height * 4)
            return RAT_EINVAL;
        in->width = im->width;
        in->height = im->height;
    } else {                            /* a sound */
        if (in->size < 44 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
            return RAT_EINVAL;
    }
    return 0;
}

static uint64_t max_size(uint32_t kind)
{
    switch (kind) {
    case CLIP_KIND_TEXT:  return CLIP_TEXT_MAX;
    case CLIP_KIND_COPY:
    case CLIP_KIND_CUT:   return CLIP_LIST_MAX;
    case CLIP_KIND_IMAGE:
    case CLIP_KIND_SOUND: return CLIP_DATA_MAX;
    }
    return 0;
}

/* Make a copy of data the item. On an error the old one stays. */
static int64_t set(uint32_t kind, const void *data, uint64_t size)
{
    struct clip_info in = { .kind = kind, .size = size };
    struct rat_shm own;
    int64_t r = sys_shm_create(size, &own);
    if (r < 0)
        return r;
    memcpy((void *)own.address, data, size);
    if ((r = check(&in, (const uint8_t *)own.address)) < 0) {
        sys_shm_unmap(own.address);
        return r;
    }
    drop();
    in.serial = item.info.serial;
    item.info = in;
    item.data = (uint8_t *)own.address;
    return 0;
}

static int64_t put(const struct clip_call *c)
{
    uint64_t max = max_size(c->kind);
    if (!max || !c->size)
        return RAT_EINVAL;
    if (c->size > max)
        return RAT_ENOSPC;
    struct rat_shm theirs;
    int64_t at = sys_shm_map_info(c->shm, &theirs);
    if (at < 0)
        return at;
    int64_t r = theirs.size < c->size ? RAT_EINVAL : set(c->kind, (const void *)at, c->size);
    sys_shm_unmap((uint64_t)at);
    return r;
}

static int64_t fetch(const struct clip_call *c)
{
    if (!item.data || c->serial != item.info.serial || c->size != item.info.size)
        return RAT_EAGAIN;
    struct rat_shm theirs;
    /* Writable or not at all: writing to a read-only mapping would end us. */
    int64_t at = sys_shm_map_info(c->shm | RAT_SHM_WRITABLE, &theirs);
    if (at < 0)
        return at;
    int64_t r = theirs.size < c->size ? RAT_EINVAL : 0;
    if (r == 0)
        memcpy((void *)at, item.data, c->size);
    sys_shm_unmap((uint64_t)at);
    return r;
}

/* The calls of old programs: one string of at most 255 bytes. */
static int64_t old_set(struct clip_request *q)
{
    q->path[CLIP_PATH_MAX - 1] = '\0';
    uint64_t n = strlen(q->path);
    if (q->kind == CLIP_KIND_NONE || (q->kind == CLIP_KIND_TEXT && n == 0)) {
        drop();
        return 0;
    }
    if (q->kind == CLIP_KIND_TEXT)
        return set(q->kind, q->path, n);
    if (q->kind == CLIP_KIND_COPY || q->kind == CLIP_KIND_CUT)
        return set(q->kind, q->path, n + 1);
    return RAT_EINVAL;
}

static void old_get(struct clip_reply *rep)
{
    memset(rep, 0, sizeof *rep);
    int files = item.info.kind == CLIP_KIND_COPY || item.info.kind == CLIP_KIND_CUT;
    if ((files && item.info.count == 1) ||
        (item.info.kind == CLIP_KIND_TEXT && item.info.size < CLIP_PATH_MAX)) {
        rep->kind = item.info.kind;
        memcpy(rep->path, item.data, item.info.size);
    }
}

/* 0 to 0xFFFFFFFE, or RAT_NO_ID. */
static uint32_t number(const char *s)
{
    uint64_t v = 0;
    if (!*s)
        return RAT_NO_ID;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || (v = v * 10 + (uint64_t)(*s - '0')) >= RAT_NO_ID)
            return RAT_NO_ID;
    }
    return (uint32_t)v;
}

int main(int argc, char **argv)
{
    uint32_t owner = argc == 3 ? number(argv[1]) : RAT_NO_ID;
    uint32_t group = argc == 3 ? number(argv[2]) : RAT_NO_ID;
    if (owner == RAT_NO_ID || group == RAT_NO_ID) {
        rat_printf("usage: clipd UID GID\n");
        return 2;
    }
    int64_t r = sys_register("clip");
    if (r < 0) {
        rat_printf("clipd: no name (%ld)\n", (long)r);
        return 1;
    }
    if (sys_setcred(owner, group) < 0) {         /* for good */
        rat_printf("clipd: cannot become user %u\n", owner);
        return 1;
    }
    item.info.serial = 1;

    for (;;) {
        static union {
            struct { uint32_t op, kind; } head;
            struct clip_request old;
            struct clip_call call;
        } q;
        uint64_t len = 0;
        uint32_t uid, gid;
        memset(&q, 0, sizeof q);
        int64_t client = sys_accept_cred(&q, sizeof q, &len, 0, &uid, &gid);
        if (client < 0)
            continue;

        int64_t r = RAT_EINVAL;
        if (uid != owner && uid != 0) {
            r = RAT_EPERM;
        } else if (len >= sizeof q.head && q.head.op == CLIP_SET) {
            r = old_set(&q.old);
        } else if (len >= sizeof q.head && q.head.op == CLIP_GET) {
            static struct clip_reply rep;
            old_get(&rep);
            sys_reply((uint64_t)client, &rep, sizeof rep);
            continue;
        } else if (len >= sizeof q.call && q.head.op >= CLIP_INFO && q.head.op <= CLIP_CLEAR) {
            r = 0;
            if (q.head.op == CLIP_PUT)
                r = put(&q.call);
            else if (q.head.op == CLIP_FETCH)
                r = fetch(&q.call);
            else if (q.head.op == CLIP_CLEAR && q.call.serial && q.call.serial != item.info.serial)
                r = RAT_EAGAIN;
            else if (q.head.op == CLIP_CLEAR)
                drop();
            struct clip_info rep = item.info;
            rep.status = r;
            sys_reply((uint64_t)client, &rep, sizeof rep);
            continue;
        }
        sys_reply((uint64_t)client, &r, sizeof r);
    }
}
