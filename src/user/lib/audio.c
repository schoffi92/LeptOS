#include "audio.h"
#include "rat.h"

static int64_t find_server(void)
{
    return sys_lookup("audio");
}

static int64_t call(int64_t server, struct audio_request *rq, struct audio_reply *rp)
{
    int64_t n = sys_call((uint64_t)server, rq, sizeof *rq, rp, sizeof *rp);
    if (n < 0)
        return n;
    if ((uint64_t)n < sizeof(int64_t))
        return RAT_EIO;
    return rp->status;
}

int audio_open(struct audio_stream *s, uint32_t rate, uint32_t channels, const char *name)
{
    s->ring = 0;
    s->server = find_server();
    if (s->server < 0)
        return (int)s->server;

    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_OPEN;
    rq.rate = rate;
    rq.channels = channels;
    for (int i = 0; name && name[i] && i < AUDIO_NAME_MAX - 1; i++)
        rq.name[i] = name[i];

    int64_t st = call(s->server, &rq, &rp);
    if (st < 0)
        return (int)st;
    int64_t addr = sys_shm_map(rp.shm_id);
    if (addr < 0) {
        rq.op = AUDIO_CLOSE;
        rq.stream = rp.stream;
        call(s->server, &rq, &rp);
        return (int)addr;
    }
    s->id = rp.stream;
    s->frames = rp.frames;
    s->channels = channels;
    s->ring = (struct audio_ring *)addr;
    return 0;
}

uint32_t audio_space(const struct audio_stream *s)
{
    uint64_t w = s->ring->write_pos;        /* only we write it */
    uint64_t r = __atomic_load_n(&s->ring->read_pos, __ATOMIC_ACQUIRE);
    uint64_t used = w - r;
    return used >= s->frames ? 0 : (uint32_t)(s->frames - used);
}

int64_t audio_write(struct audio_stream *s, const int16_t *frames, uint32_t count)
{
    uint32_t done = 0;
    uint32_t mask = s->frames - 1, waits = 0;
    while (done < count && s->server >= 0) {
        uint32_t space = audio_space(s);
        if (space == 0) {
            sys_sleep(5);                   /* audiod takes a period every few ms */
            /* Long without room (half a second): is it still the one we
               opened the stream with? Another knows nothing of our ring. */
            if (++waits % 100 == 0 && find_server() != s->server)
                s->server = RAT_ENOENT;
            continue;
        }
        waits = 0;
        uint32_t n = count - done < space ? count - done : space;
        uint64_t w = s->ring->write_pos;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t slot = (uint32_t)((w + i) & mask) * s->channels;
            for (uint32_t c = 0; c < s->channels; c++)
                s->ring->data[slot + c] = frames[(done + i) * s->channels + c];
        }
        /* Release: the samples must be in memory before audiod can see the
           new write_pos, or it could mix stale data. */
        __atomic_store_n(&s->ring->write_pos, w + n, __ATOMIC_RELEASE);
        done += n;
    }
    return done;
}

int audio_drain(struct audio_stream *s, uint32_t timeout_ms)
{
    int64_t deadline = sys_clock() + (int64_t)timeout_ms * 1000000;
    while (audio_space(s) < s->frames) {
        if (s->server < 0)
            return RAT_ENOENT;              /* audio_write saw it gone */
        if (sys_clock() > deadline)
            return RAT_ETIMEOUT;
        sys_sleep(5);
    }
    return 0;
}

int audio_set_volume(struct audio_stream *s, uint32_t volume)
{
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_VOLUME;
    rq.stream = s->id;
    rq.volume = volume;
    return (int)call(s->server, &rq, &rp);
}

int audio_close(struct audio_stream *s)
{
    if (!s->ring)
        return RAT_EINVAL;
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_CLOSE;
    rq.stream = s->id;
    int64_t st = s->server < 0 ? s->server : call(s->server, &rq, &rp);
    sys_shm_unmap((uint64_t)s->ring);
    s->ring = 0;
    return (int)st;
}

static int info_call(uint32_t op, struct audio_info *out)
{
    int64_t server = find_server();
    if (server < 0)
        return (int)server;
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = op;
    int64_t st = call(server, &rq, &rp);
    if (st == 0)
        *out = rp.info;
    return (int)st;
}

int audio_get_info(struct audio_info *out) { return info_call(AUDIO_INFO, out); }
int audio_peek_info(struct audio_info *out) { return info_call(AUDIO_PEEK, out); }

int audio_set_protection(int on)
{
    int64_t server = find_server();
    if (server < 0)
        return (int)server;
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_PROTECT;
    rq.volume = on != 0;
    return (int)call(server, &rq, &rp);
}

int audio_set_app_volume(const char *name, uint32_t volume)
{
    int64_t server = find_server();
    if (server < 0)
        return (int)server;
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_APP_VOLUME;
    rq.volume = volume;
    for (int i = 0; name && name[i] && i < AUDIO_NAME_MAX - 1; i++)
        rq.name[i] = name[i];
    return (int)call(server, &rq, &rp);
}

int audio_reset_volumes(void)
{
    int64_t server = find_server();
    if (server < 0)
        return (int)server;
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_RESET;
    return (int)call(server, &rq, &rp);
}

int audio_list_apps(struct audio_list *out)
{
    int64_t server = find_server();
    if (server < 0)
        return (int)server;
    struct audio_request rq;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_LIST;
    int64_t n = sys_call((uint64_t)server, &rq, sizeof rq, out, sizeof *out);
    if (n < 0)
        return (int)n;
    if ((uint64_t)n < sizeof *out)
        return RAT_EIO;
    if (out->count > AUDIO_LIST_MAX)
        out->count = AUDIO_LIST_MAX;
    return (int)out->status;
}

int audio_set_master(uint32_t volume)
{
    int64_t server = find_server();
    if (server < 0)
        return (int)server;
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_VOLUME;
    rq.stream = AUDIO_MASTER;
    rq.volume = volume;
    return (int)call(server, &rq, &rp);
}
