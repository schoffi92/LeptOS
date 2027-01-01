#include "snddrv.h"
#include "rat.h"

void snd_link_init(struct snd_link *l, const char *name, uint32_t rate)
{
    memset(l, 0, sizeof *l);
    for (int i = 0; name[i] && i < AUDIO_NAME_MAX - 1; i++)
        l->name[i] = name[i];
    l->rate = rate;
    l->audiod = -1;
}

void snd_init(struct snd_link *l, const char *name, uint32_t rate)
{
    snd_link_init(l, name, rate);
    sys_register("sound");
    sys_procctl(RAT_PROC_SETRT, 0, AUDIO_RT_DRIVER);    /* the card waits for nobody */
}

static void attach(struct snd_link *l)
{
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_ATTACH;
    rq.rate = l->rate;
    rq.frames = l->want_frames;
    rq.stream = l->plugged ? AUDIO_PLUGGED : 0;
    memcpy(rq.name, l->name, AUDIO_NAME_MAX);
    if (sys_call((uint64_t)l->audiod, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        rat_printf("%s: %s\n", l->name, rp.status == RAT_EEXIST ? "another sound card is in use; waiting"
                                                             : "audiod refused us");
        return;
    }
    int64_t addr = sys_shm_map(rp.shm_id);
    if (addr < 0)
        return;
    l->frames = rp.frames;
    l->taken = 0;
    l->ring = (struct audio_ring *)addr;

    if (!l->record)
        return;
    rq.op = AUDIO_MIC;
    if (sys_call((uint64_t)l->audiod, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0 ||
        (addr = sys_shm_map(rp.shm_id)) < 0) {
        rat_printf("%s: no microphone: audiod refused it\n", l->name);
        return;
    }
    l->mic_frames = rp.frames;
    l->given = 0;
    l->mic = (struct audio_ring *)addr;
}

static void record(struct snd_link *l, int on)
{
    if (l->record && on != l->recording)
        l->record(on);
    l->recording = on;
}

/* The rings go; the card plays silence and records nothing. */
static void detach(struct snd_link *l)
{
    record(l, 0);
    if (l->mic)
        sys_shm_unmap((uint64_t)l->mic);
    l->mic = 0;
    if (l->ring)
        sys_shm_unmap((uint64_t)l->ring);
    l->ring = 0;
}

void snd_look(struct snd_link *l)
{
    if (l->audiod >= 0 || (l->audiod = sys_lookup("audio")) < 0)
        return;
    if (sys_watch((uint64_t)l->audiod) < 0) {   /* first: it may end any moment */
        l->audiod = -1;                     /* it just did: look again */
        return;
    }
    attach(l);
}

int snd_handle(struct snd_link *l, int64_t from, const struct rat_message *m)
{
    if (l->audiod < 0)
        return 0;
    if (from == RAT_KERNEL_PID && m->type == RAT_MSG_EXITED) {
        uint64_t pid;
        memcpy(&pid, m->data, sizeof pid);
        if ((int64_t)pid != l->audiod)
            return 0;
        detach(l);                          /* restarted, perhaps: look again */
        l->audiod = -1;
        return 1;
    }
    if (from != l->audiod)
        return 0;
    if (m->type == AUDIO_MSG_DETACH)
        detach(l);
    if (m->type == AUDIO_MSG_ATTACH) {
        detach(l);                          /* (its DETACH may not have reached us) */
        attach(l);
    }
    if (m->type == AUDIO_MSG_MIC && l->mic) {
        uint32_t on;
        memcpy(&on, m->data, sizeof on);
        record(l, on != 0);
    }
    return 1;
}

void snd_leave(struct snd_link *l)
{
    struct audio_request rq;
    struct audio_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = AUDIO_LEAVE;
    detach(l);
    if (l->audiod >= 0)
        sys_call((uint64_t)l->audiod, &rq, sizeof rq, &rp, sizeof rp);
}

int64_t snd_wait(struct snd_link *l, struct rat_message *m)
{
    return snd_wait_ms(l, m, 0);
}

int64_t snd_wait_ms(struct snd_link *l, struct rat_message *m, uint64_t timeout_ms)
{
    for (;;) {
        snd_look(l);
        /* Until audiod is found, wake up now and then to look again. */
        l->asked = sys_clock();
        int64_t from = l->audiod >= 0 && !timeout_ms ? sys_receive(m)
                     : sys_receive_timeout(m, timeout_ms ? timeout_ms : 50);
        if (from == RAT_ETIMEOUT) {
            if (timeout_ms)
                return RAT_ETIMEOUT;
            continue;
        }
        if (!snd_handle(l, from, m))
            return from;
    }
}

void snd_fill(struct snd_link *l, int16_t *dst, uint32_t frames)
{
    uint32_t n = 0;
    struct audio_ring *ring = l->ring;
    l->played += frames;
    if (ring) {
        uint64_t w = __atomic_load_n(&ring->write_pos, __ATOMIC_ACQUIRE);
        uint64_t avail = w - l->taken;
        if (avail > l->frames)
            avail = 0;              /* nonsense: play silence */
        n = avail < frames ? (uint32_t)avail : frames;
        uint32_t mask = l->frames - 1;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t slot = (uint32_t)((l->taken + i) & mask) * 2;
            dst[i * 2]     = ring->data[slot];
            dst[i * 2 + 1] = ring->data[slot + 1];
        }
        l->taken += n;
        __atomic_store_n(&ring->read_pos, l->taken, __ATOMIC_RELEASE);
        if (n < frames)
            ring->xruns++;          /* audiod fell behind */
    }
    for (uint32_t i = n; i < frames; i++)
        dst[i * 2] = dst[i * 2 + 1] = 0;
}

int snd_missed(struct snd_link *l)
{
    int64_t now = sys_clock(), past = now - l->missed_from;
    if (now - l->asked > 25000000)          /* 10 ms asked for, a tick or two */
        return 0;
    l->missed++;
    if (past < 500000000)
        return 0;
    /* At least 20 a second, and less than nine tenths of the clock's pace. */
    uint64_t ms = (uint64_t)past / 1000000;
    int behind = l->missed >= ms / 50 && l->played < ms * l->rate / 1000 * 9 / 10;
    l->missed_from = now;
    l->missed = 0;
    l->played = 0;
    return behind;
}

void snd_consumed(struct snd_link *l)
{
    if (!l->ring)
        return;
    struct rat_message m;
    memset(&m, 0, sizeof m);
    m.type = AUDIO_MSG_CONSUMED;
    sys_send((uint64_t)l->audiod, &m);
}

/* audiod keeps up or skips: we never wait for it. */
void snd_mic(struct snd_link *l, const int16_t *src, uint32_t frames)
{
    if (!l->mic || !l->recording)
        return;
    uint32_t mask = l->mic_frames - 1;
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t slot = (uint32_t)((l->given + i) & mask) * 2;
        l->mic->data[slot]     = src[i * 2];
        l->mic->data[slot + 1] = src[i * 2 + 1];
    }
    l->given += frames;
    __atomic_store_n(&l->mic->period, frames, __ATOMIC_RELAXED);
    __atomic_store_n(&l->mic->write_pos, l->given, __ATOMIC_RELEASE);
}
